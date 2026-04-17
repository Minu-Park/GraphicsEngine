#include "GraphicsWidget.h"

#include <QMouseEvent>
#include <QResizeEvent>
#include <QVBoxLayout>

#include <QVTKOpenGLNativeWidget.h>

#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkFloatArray.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkImageActor.h>
#include <vtkImageData.h>
#include <vtkImageProperty.h>
#include <vtkLookupTable.h>
#include <vtkPointData.h>
#include <vtkPointPicker.h>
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

class TrackingVtkWidget final : public QVTKOpenGLNativeWidget
{
    Q_OBJECT

public:
    explicit TrackingVtkWidget(QWidget* parent = nullptr)
        : QVTKOpenGLNativeWidget(parent)
    {
        setMouseTracking(true);
    }

signals:
    void mouseMoved(const QPoint& position);
    void pointerLeft();
    void resized();

protected:
    void mouseMoveEvent(QMouseEvent* event) override
    {
        QVTKOpenGLNativeWidget::mouseMoveEvent(event);
        emit mouseMoved(event->position().toPoint());
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QVTKOpenGLNativeWidget::resizeEvent(event);
        emit resized();
    }

    void leaveEvent(QEvent* event) override
    {
        QVTKOpenGLNativeWidget::leaveEvent(event);
        emit pointerLeft();
    }
};
}

GraphicsWidget::GraphicsWidget(QWidget* parent)
    : QWidget(parent)
    , m_renderWindow(vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New())
    , m_renderer(vtkSmartPointer<vtkRenderer>::New())
    , m_imageData(vtkSmartPointer<vtkImageData>::New())
    , m_imageActor(vtkSmartPointer<vtkImageActor>::New())
    , m_surfaceData(vtkSmartPointer<vtkPolyData>::New())
    , m_pointCloudData(vtkSmartPointer<vtkPolyData>::New())
    , m_surfaceMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_pointCloudMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_surfaceActor(vtkSmartPointer<vtkActor>::New())
    , m_pointCloudActor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
    , m_pointPicker(vtkSmartPointer<vtkPointPicker>::New())
{
    initializeWidget();
}

void GraphicsWidget::clearFrame()
{
    m_frame = {};
    m_pointCloud = {};
    m_imageData->Initialize();
    m_surfaceData->Initialize();
    m_pointCloudData->Initialize();
    m_renderer->RemoveAllViewProps();
    emit hoverInfoChanged(QString());
    scheduleRender(true);
}

void GraphicsWidget::setFrame(const RangeFrame& frame)
{
    if (!frame.isValid())
    {
        throw std::invalid_argument("GraphicsWidget::setFrame received an invalid RangeFrame.");
    }

    // A structured range frame currently rebuilds both the image scalar data and
    // the triangulated surface because GraphicsWidget still supports dual-purpose use.
    m_frame = frame;
    m_pointCloud = {};
    m_pointCloudData->Initialize();
    rebuildImagePipeline();
    rebuildSurfacePipeline();
    applyViewMode();
    resetCamera();
    scheduleRender();
}

void GraphicsWidget::setPointCloud(const PointCloudData& cloud)
{
    if (!cloud.isValid())
    {
        throw std::invalid_argument("GraphicsWidget::setPointCloud received an invalid PointCloudData.");
    }

    // The current implementation treats point-cloud display as mutually exclusive
    // with RangeFrame surface display inside this widget instance.
    m_pointCloud = cloud;
    m_frame = {};
    m_surfaceData->Initialize();

    vtkNew<vtkPoints> points;
    vtkNew<vtkCellArray> vertices;
    vtkNew<vtkUnsignedCharArray> colors;
    colors->SetName("RGB");
    colors->SetNumberOfComponents(3);

    const std::size_t pointCount = cloud.xyz.size() / 3U;
    points->Allocate(pointCount);
    vertices->AllocateEstimate(static_cast<vtkIdType>(pointCount), 1);
    if (cloud.rgb.size() >= pointCount * 3U)
    {
        colors->Allocate(static_cast<vtkIdType>(pointCount * 3U));
    }

    for (std::size_t index = 0; index < pointCount; ++index)
    {
        if (!cloud.validMask.empty() && cloud.validMask[index] == 0U)
        {
            continue;
        }

        const vtkIdType pointId = points->InsertNextPoint(cloud.xyz[index * 3U],
                                                          cloud.xyz[index * 3U + 1U],
                                                          cloud.xyz[index * 3U + 2U]);
        vertices->InsertNextCell(1);
        vertices->InsertCellPoint(pointId);

        if (cloud.rgb.size() >= pointCount * 3U)
        {
            const unsigned char rgb[3]{
                cloud.rgb[index * 3U],
                cloud.rgb[index * 3U + 1U],
                cloud.rgb[index * 3U + 2U]
            };
            colors->InsertNextTypedTuple(rgb);
        }
    }

    m_pointCloudData->SetPoints(points);
    m_pointCloudData->SetVerts(vertices);
    if (colors->GetNumberOfTuples() > 0)
    {
        m_pointCloudData->GetPointData()->SetScalars(colors);
    }
    else
    {
        m_pointCloudData->GetPointData()->SetScalars(nullptr);
    }

    m_pointCloudMapper->SetInputData(m_pointCloudData);
    if (m_pointCloudData->GetPointData() != nullptr && m_pointCloudData->GetPointData()->GetScalars() != nullptr)
    {
        m_pointCloudMapper->ScalarVisibilityOn();
    }
    else
    {
        m_pointCloudMapper->ScalarVisibilityOff();
        m_pointCloudActor->GetProperty()->SetColor(0.90, 0.90, 0.95);
    }

    m_viewMode = GraphicsViewMode::ThreeD;
    applyViewMode();
    resetCamera();
    scheduleRender();
}

void GraphicsWidget::setPolyData(vtkSmartPointer<vtkPolyData> polyData)
{
    if (polyData == nullptr)
    {
        clearFrame();
        return;
    }

    m_pointCloud = {};
    m_frame = {};
    m_pointCloudData->Initialize();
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
    scheduleRender();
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
    scheduleRender();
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

void GraphicsWidget::setPointInspectionEnabled(const bool enabled)
{
    m_pointInspectionEnabled = enabled;
    if (!enabled)
    {
        emit hoverInfoChanged(QString());
    }
}

bool GraphicsWidget::isPointInspectionEnabled() const noexcept
{
    return m_pointInspectionEnabled;
}

GraphicsViewMode GraphicsWidget::viewMode() const noexcept
{
    return m_viewMode;
}

void GraphicsWidget::initializeWidget()
{
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);

    auto* trackingWidget = new TrackingVtkWidget(this);
    m_vtkWidget = trackingWidget;
    m_layout->addWidget(m_vtkWidget);
    m_resizeSettledTimer = new QTimer(this);
    m_resizeSettledTimer->setSingleShot(true);
    m_resizeSettledTimer->setInterval(120);

    m_vtkWidget->setRenderWindow(m_renderWindow);
    m_renderWindow->AddRenderer(m_renderer);

    m_renderer->SetBackground(kBackgroundRed, kBackgroundGreen, kBackgroundBlue);
    m_pointPicker->SetTolerance(0.01);
    m_pointPicker->PickFromListOn();

    m_lookupTable->SetNumberOfTableValues(256);
    m_lookupTable->SetHueRange(0.667, 0.0);
    m_lookupTable->Build();

    m_surfaceMapper->SetInputData(m_surfaceData);
    m_surfaceMapper->ScalarVisibilityOn();
    m_surfaceMapper->SetLookupTable(m_lookupTable);
    m_surfaceMapper->UseLookupTableScalarRangeOn();

    m_surfaceActor->SetMapper(m_surfaceMapper);
    m_surfaceActor->GetProperty()->SetInterpolationToPhong();
    m_pointCloudMapper->SetInputData(m_pointCloudData);
    m_pointCloudActor->SetMapper(m_pointCloudMapper);
    m_pointCloudActor->GetProperty()->SetRepresentationToPoints();
    m_pointCloudActor->GetProperty()->SetPointSize(2.0);

    m_imageActor->GetProperty()->SetInterpolationTypeToNearest();

    connect(trackingWidget, &TrackingVtkWidget::mouseMoved, this, [this](const QPoint& position)
    {
        updateHoverInfo(position);
    });
    connect(trackingWidget, &TrackingVtkWidget::pointerLeft, this, [this]()
    {
        emit hoverInfoChanged(QString());
    });
    connect(trackingWidget, &TrackingVtkWidget::resized, this, [this]()
    {
        beginInteractiveResize();
    });
    connect(m_resizeSettledTimer, &QTimer::timeout, this, [this]()
    {
        m_resizeInProgress = false;
        scheduleRender();
    });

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
    if (computeScalarRange(minValue, maxValue, true))
    {
        m_surfaceMapper->SetScalarRange(minValue, maxValue);
    }
}

void GraphicsWidget::applyViewMode()
{
    // Renderer actor ownership is centralized here so callers can mutate data
    // first and then switch modes without duplicating visibility bookkeeping.
    m_renderer->RemoveAllViewProps();

    if (m_viewMode == GraphicsViewMode::TwoD)
    {
        m_pointPicker->InitializePickList();
        m_renderer->AddActor(m_imageActor);
        vtkCamera* camera = m_renderer->GetActiveCamera();
        camera->ParallelProjectionOn();
    }
    else
    {
        if (m_pointCloudData->GetNumberOfPoints() > 0)
        {
            m_pointPicker->InitializePickList();
            m_pointPicker->AddPickList(m_pointCloudActor);
            m_renderer->AddActor(m_pointCloudActor);
        }
        else
        {
            m_pointPicker->InitializePickList();
            m_pointPicker->AddPickList(m_surfaceActor);
            m_renderer->AddActor(m_surfaceActor);
        }
        vtkCamera* camera = m_renderer->GetActiveCamera();
        camera->ParallelProjectionOff();
    }
}

bool GraphicsWidget::computeScalarRange(double& minValue, double& maxValue, const bool useWorldZ) const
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

        const double rawValue = static_cast<double>(m_frame.zValues[index]);
        const double value = useWorldZ ? (m_frame.zOffsetMm + rawValue * m_frame.zScaleMm) : rawValue;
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

void GraphicsWidget::updateHoverInfo(const QPoint& widgetPosition)
{
    if (!m_pointInspectionEnabled
        || m_viewMode != GraphicsViewMode::ThreeD
        || m_resizeInProgress
        || m_vtkWidget == nullptr
        || !m_vtkWidget->isVisible()
        || m_vtkWidget->width() <= 0
        || m_vtkWidget->height() <= 0)
    {
        return;
    }

    const int pickX = widgetPosition.x();
    const int pickY = m_vtkWidget->height() - widgetPosition.y() - 1;
    if (!m_pointPicker->Pick(pickX, pickY, 0.0, m_renderer))
    {
        emit hoverInfoChanged(QString());
        return;
    }

    const vtkIdType pointId = m_pointPicker->GetPointId();
    vtkPolyData* activeData = nullptr;
    if (m_pointCloudData->GetNumberOfPoints() > 0)
    {
        activeData = m_pointCloudData;
    }
    else if (m_surfaceData->GetNumberOfPoints() > 0)
    {
        activeData = m_surfaceData;
    }

    if (activeData == nullptr || pointId < 0 || pointId >= activeData->GetNumberOfPoints())
    {
        emit hoverInfoChanged(QString());
        return;
    }

    double point[3]{};
    activeData->GetPoint(pointId, point);

    QString detail = tr("Point %1  X %2  Y %3  Z %4")
        .arg(pointId)
        .arg(point[0], 0, 'f', 3)
        .arg(point[1], 0, 'f', 3)
        .arg(point[2], 0, 'f', 3);

    if (vtkDataArray* scalars = activeData->GetPointData()->GetScalars();
        scalars != nullptr && scalars->GetNumberOfComponents() == 1)
    {
        detail += tr("  S %1").arg(scalars->GetTuple1(pointId), 0, 'f', 3);
    }
    else if (vtkUnsignedCharArray* colors = vtkUnsignedCharArray::SafeDownCast(activeData->GetPointData()->GetScalars());
             colors != nullptr && colors->GetNumberOfComponents() == 3)
    {
        unsigned char rgb[3]{};
        colors->GetTypedTuple(pointId, rgb);
        detail += tr("  RGB [%1, %2, %3]").arg(rgb[0]).arg(rgb[1]).arg(rgb[2]);
    }

    emit hoverInfoChanged(detail);
}

void GraphicsWidget::scheduleRender(const bool allowEmpty)
{
    if (m_renderQueued || m_renderWindow == nullptr || m_vtkWidget == nullptr)
    {
        return;
    }

    m_renderQueued = true;
    QTimer::singleShot(0, this, [this, allowEmpty]()
    {
        m_renderQueued = false;

        if (m_renderWindow == nullptr || m_vtkWidget == nullptr || !m_vtkWidget->isVisible())
        {
            return;
        }

        if (!allowEmpty && !hasRenderableContent())
        {
            return;
        }

        // Coalesce repeated mode/data/resize-triggered refreshes into one VTK render.
        m_renderWindow->Render();
    });
}

void GraphicsWidget::beginInteractiveResize()
{
    m_resizeInProgress = true;
    emit hoverInfoChanged(QString());
    if (m_resizeSettledTimer != nullptr)
    {
        m_resizeSettledTimer->start();
    }
}

bool GraphicsWidget::hasRenderableContent() const noexcept
{
    if (m_viewMode == GraphicsViewMode::TwoD)
    {
        return m_imageData != nullptr && m_imageData->GetPointData() != nullptr && m_imageData->GetNumberOfPoints() > 0;
    }

    return (m_pointCloudData != nullptr && m_pointCloudData->GetNumberOfPoints() > 0)
        || (m_surfaceData != nullptr && m_surfaceData->GetNumberOfPoints() > 0);
}

#include "GraphicsWidget.moc"
