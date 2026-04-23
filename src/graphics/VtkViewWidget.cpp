#include "VtkViewWidget.h"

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
#include <utility>

namespace
{
constexpr double kBackgroundRed = 0.11;
constexpr double kBackgroundGreen = 0.12;
constexpr double kBackgroundBlue = 0.14;

[[nodiscard]] double rangeFrameWorldX(const RangeFrame& frame, const std::size_t index, const int x) noexcept
{
    if (!frame.xValues.empty())
    {
        return frame.xValues[index];
    }

    return frame.xOffsetMm + static_cast<double>(x) * frame.xScaleMm;
}

[[nodiscard]] double rangeFrameWorldY(const RangeFrame& frame, const std::size_t index, const int y) noexcept
{
    if (!frame.yValues.empty())
    {
        return frame.yValues[index];
    }

    return frame.yOffsetMm + static_cast<double>(y) * frame.yScaleMm;
}

[[nodiscard]] double rangeFrameWorldZ(const RangeFrame& frame, const std::size_t index) noexcept
{
    return frame.zOffsetMm + static_cast<double>(frame.zValues[index]) * frame.zScaleMm;
}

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

VtkViewWidget::VtkViewWidget(QWidget* parent)
    : QWidget(parent)
    , m_renderWindow(vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New())
    , m_renderer(vtkSmartPointer<vtkRenderer>::New())
    , m_surfaceData(vtkSmartPointer<vtkPolyData>::New())
    , m_pointCloudData(vtkSmartPointer<vtkPolyData>::New())
    , m_surfacePoints(vtkSmartPointer<vtkPoints>::New())
    , m_surfaceTriangles(vtkSmartPointer<vtkCellArray>::New())
    , m_surfaceScalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_pointCloudPoints(vtkSmartPointer<vtkPoints>::New())
    , m_pointCloudVertices(vtkSmartPointer<vtkCellArray>::New())
    , m_pointCloudColors(vtkSmartPointer<vtkUnsignedCharArray>::New())
    , m_surfaceMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_pointCloudMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_surfaceActor(vtkSmartPointer<vtkActor>::New())
    , m_pointCloudActor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
    , m_pointPicker(vtkSmartPointer<vtkPointPicker>::New())
{
    initializeWidget();
}

void VtkViewWidget::clearData()
{
    m_frame = {};
    m_pointCloud = {};
    m_surfaceData->Initialize();
    m_pointCloudData->Initialize();
    invalidateSurfaceCache();
    m_renderer->RemoveAllViewProps();
    m_pointPicker->InitializePickList();
    m_activeActorKind = ActiveActorKind::None;
    m_initialCamera = {};
    emit hoverInfoChanged(QString());
    scheduleRender(true);
}

void VtkViewWidget::setRangeFrame(const RangeFrame& frame)
{
    setRangeFrame(RangeFrame(frame));
}

void VtkViewWidget::setRangeFrame(RangeFrame&& frame)
{
    if (!frame.isValid())
    {
        throw std::invalid_argument("VtkViewWidget::setFrame received an invalid RangeFrame.");
    }

    const bool shouldResetCamera = !hasRenderableContent();
    m_frame = std::move(frame);
    m_pointCloud = {};
    m_pointCloudData->Initialize();
    rebuildSurfacePipeline();
    applyActiveActor();
    if (shouldResetCamera)
    {
        establishInitialCamera();
    }
    scheduleRender();
}

void VtkViewWidget::setPointCloud(const PointCloudData& cloud)
{
    if (!cloud.isValid())
    {
        throw std::invalid_argument("VtkViewWidget::setPointCloud received an invalid PointCloudData.");
    }

    applyPointCloudData(cloud);
}

void VtkViewWidget::setPointCloud(PointCloudData&& cloud)
{
    if (!cloud.isValid())
    {
        throw std::invalid_argument("VtkViewWidget::setPointCloud received an invalid PointCloudData.");
    }

    applyPointCloudData(cloud);
}

void VtkViewWidget::applyPointCloudData(const PointCloudData& cloud)
{
    const bool shouldResetCamera = !hasRenderableContent();
    m_pointCloud = {};
    m_frame = {};
    m_surfaceData->Initialize();
    invalidateSurfaceCache();

    rebuildPointCloudPipeline(cloud);
    if (m_pointCloudData->GetPointData() != nullptr && m_pointCloudData->GetPointData()->GetScalars() != nullptr)
    {
        m_pointCloudMapper->ScalarVisibilityOn();
    }
    else
    {
        m_pointCloudMapper->ScalarVisibilityOff();
        m_pointCloudActor->GetProperty()->SetColor(0.90, 0.90, 0.95);
    }

    applyActiveActor();
    if (shouldResetCamera)
    {
        establishInitialCamera();
    }
    scheduleRender();
}

void VtkViewWidget::setPolyData(vtkSmartPointer<vtkPolyData> polyData)
{
    if (polyData == nullptr)
    {
        clearData();
        return;
    }

    m_pointCloud = {};
    m_frame = {};
    m_pointCloudData->Initialize();
    invalidateSurfaceCache();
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

    applyActiveActor();
    establishInitialCamera();
    scheduleRender();
}

void VtkViewWidget::resetCamera()
{
    if (!m_initialCamera.valid)
    {
        establishInitialCamera();
        return;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->SetPosition(m_initialCamera.position.data());
    camera->SetFocalPoint(m_initialCamera.focalPoint.data());
    camera->SetViewUp(m_initialCamera.viewUp.data());
    camera->SetViewAngle(m_initialCamera.viewAngle);
    camera->SetParallelScale(m_initialCamera.parallelScale);
    camera->SetParallelProjection(m_initialCamera.parallelProjection);
    m_renderer->ResetCameraClippingRange();
    scheduleRender();
}

void VtkViewWidget::rotateCamera(const double azimuthDegrees, const double elevationDegrees)
{
    if (!hasRenderableContent())
    {
        return;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->Azimuth(azimuthDegrees);
    camera->Elevation(elevationDegrees);
    camera->OrthogonalizeViewUp();
    m_renderer->ResetCameraClippingRange();
    scheduleRender();
}

void VtkViewWidget::zoomCamera(const double factor)
{
    if (!hasRenderableContent() || factor <= 0.0)
    {
        return;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->Dolly(factor);
    m_renderer->ResetCameraClippingRange();
    scheduleRender();
}

void VtkViewWidget::establishInitialCamera()
{
    m_renderer->ResetCamera();
    m_renderer->ResetCameraClippingRange();
    captureInitialCamera();
    scheduleRender();
}

void VtkViewWidget::captureInitialCamera()
{
    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->GetPosition(m_initialCamera.position.data());
    camera->GetFocalPoint(m_initialCamera.focalPoint.data());
    camera->GetViewUp(m_initialCamera.viewUp.data());
    m_initialCamera.viewAngle = camera->GetViewAngle();
    m_initialCamera.parallelScale = camera->GetParallelScale();
    m_initialCamera.parallelProjection = camera->GetParallelProjection() != 0;
    m_initialCamera.valid = true;
}

void VtkViewWidget::setPointInspectionEnabled(const bool enabled)
{
    m_pointInspectionEnabled = enabled;
    if (!enabled)
    {
        emit hoverInfoChanged(QString());
    }
}

bool VtkViewWidget::isPointInspectionEnabled() const noexcept
{
    return m_pointInspectionEnabled;
}

void VtkViewWidget::initializeWidget()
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

    applyActiveActor();
}

void VtkViewWidget::rebuildSurfacePipeline()
{
    const std::size_t expectedPoints = static_cast<std::size_t>(m_frame.width) * static_cast<std::size_t>(m_frame.height);
    const bool hasValidMask = !m_frame.validMask.empty();
    const bool topologyChanged = m_surfaceCacheWidth != m_frame.width
        || m_surfaceCacheHeight != m_frame.height
        || m_surfaceCacheHasValidMask != hasValidMask
        || m_surfacePointIds.size() != expectedPoints
        || m_surfacePoints == nullptr
        || m_surfaceTriangles == nullptr
        || m_surfaceScalars == nullptr
        || (hasValidMask && m_surfaceValidMask != m_frame.validMask);

    if (topologyChanged)
    {
        m_surfacePoints = vtkSmartPointer<vtkPoints>::New();
        m_surfaceTriangles = vtkSmartPointer<vtkCellArray>::New();
        m_surfaceScalars = vtkSmartPointer<vtkFloatArray>::New();
        m_surfacePoints->SetDataTypeToFloat();
        m_surfaceScalars->SetName("Height");
        m_surfacePoints->Allocate(expectedPoints);
        m_surfaceScalars->Allocate(expectedPoints);
        m_surfacePointIds.assign(expectedPoints, -1);
    }
    else
    {
        m_surfacePoints->Reset();
        m_surfaceScalars->Reset();
        std::fill(m_surfacePointIds.begin(), m_surfacePointIds.end(), -1);
    }

    bool foundValue = false;
    double minValue = std::numeric_limits<double>::max();
    double maxValue = std::numeric_limits<double>::lowest();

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

            const double worldX = rangeFrameWorldX(m_frame, index, x);
            const double worldY = rangeFrameWorldY(m_frame, index, y);
            const double worldZ = rangeFrameWorldZ(m_frame, index);

            const vtkIdType pointId = m_surfacePoints->InsertNextPoint(worldX, worldY, worldZ);
            m_surfaceScalars->InsertNextValue(static_cast<float>(worldZ));
            m_surfacePointIds[index] = pointId;
            minValue = std::min(minValue, worldZ);
            maxValue = std::max(maxValue, worldZ);
            foundValue = true;
        }
    }

    if (topologyChanged)
    {
        for (int y = 0; y < m_frame.height - 1; ++y)
        {
            for (int x = 0; x < m_frame.width - 1; ++x)
            {
                const std::size_t index00 = static_cast<std::size_t>(y) * static_cast<std::size_t>(m_frame.width)
                                          + static_cast<std::size_t>(x);
                const std::size_t index10 = index00 + 1U;
                const std::size_t index01 = index00 + static_cast<std::size_t>(m_frame.width);
                const std::size_t index11 = index01 + 1U;

                const vtkIdType p00 = m_surfacePointIds[index00];
                const vtkIdType p10 = m_surfacePointIds[index10];
                const vtkIdType p01 = m_surfacePointIds[index01];
                const vtkIdType p11 = m_surfacePointIds[index11];

                if (p00 >= 0 && p10 >= 0 && p11 >= 0)
                {
                    const std::array<vtkIdType, 3> triangleA{p00, p10, p11};
                    m_surfaceTriangles->InsertNextCell(static_cast<vtkIdType>(triangleA.size()), triangleA.data());
                }

                if (p00 >= 0 && p11 >= 0 && p01 >= 0)
                {
                    const std::array<vtkIdType, 3> triangleB{p00, p11, p01};
                    m_surfaceTriangles->InsertNextCell(static_cast<vtkIdType>(triangleB.size()), triangleB.data());
                }
            }
        }

        m_surfaceCacheWidth = m_frame.width;
        m_surfaceCacheHeight = m_frame.height;
        m_surfaceCacheHasValidMask = hasValidMask;
        m_surfaceValidMask = m_frame.validMask;
    }

    m_surfacePoints->Modified();
    m_surfaceScalars->Modified();
    m_surfaceData->SetPoints(m_surfacePoints);
    m_surfaceData->SetPolys(m_surfaceTriangles);
    m_surfaceData->GetPointData()->SetScalars(m_surfaceScalars);
    m_surfaceData->Modified();

    if (foundValue)
    {
        maxValue = (maxValue > minValue) ? maxValue : (minValue + 1.0);
        m_surfaceMapper->SetScalarRange(minValue, maxValue);
    }
}

void VtkViewWidget::rebuildPointCloudPipeline(const PointCloudData& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasRgb = cloud.rgb.size() >= pointCount * 3U;

    m_pointCloudPoints->Reset();
    m_pointCloudVertices->Reset();
    m_pointCloudColors->Reset();
    m_pointCloudColors->SetName("RGB");
    m_pointCloudColors->SetNumberOfComponents(3);

    m_pointCloudPoints->SetDataTypeToFloat();
    m_pointCloudPoints->Allocate(pointCount);
    m_pointCloudVertices->AllocateEstimate(static_cast<vtkIdType>(pointCount), 1);
    if (hasRgb)
    {
        m_pointCloudColors->Allocate(static_cast<vtkIdType>(pointCount * 3U));
    }

    for (std::size_t index = 0; index < pointCount; ++index)
    {
        if (!cloud.validMask.empty() && cloud.validMask[index] == 0U)
        {
            continue;
        }

        const vtkIdType pointId = m_pointCloudPoints->InsertNextPoint(cloud.xyz[index * 3U],
                                                                      cloud.xyz[index * 3U + 1U],
                                                                      cloud.xyz[index * 3U + 2U]);
        m_pointCloudVertices->InsertNextCell(1);
        m_pointCloudVertices->InsertCellPoint(pointId);

        if (hasRgb)
        {
            const unsigned char rgb[3]{
                cloud.rgb[index * 3U],
                cloud.rgb[index * 3U + 1U],
                cloud.rgb[index * 3U + 2U]
            };
            m_pointCloudColors->InsertNextTypedTuple(rgb);
        }
    }

    m_pointCloudPoints->Modified();
    m_pointCloudVertices->Modified();
    m_pointCloudData->SetPoints(m_pointCloudPoints);
    m_pointCloudData->SetVerts(m_pointCloudVertices);
    if (m_pointCloudColors->GetNumberOfTuples() > 0)
    {
        m_pointCloudColors->Modified();
        m_pointCloudData->GetPointData()->SetScalars(m_pointCloudColors);
    }
    else
    {
        m_pointCloudData->GetPointData()->SetScalars(nullptr);
    }
    m_pointCloudData->Modified();
}

void VtkViewWidget::invalidateSurfaceCache()
{
    m_surfacePointIds.clear();
    m_surfaceValidMask.clear();
    m_surfaceCacheWidth = 0;
    m_surfaceCacheHeight = 0;
    m_surfaceCacheHasValidMask = false;
    m_surfacePoints = vtkSmartPointer<vtkPoints>::New();
    m_surfaceTriangles = vtkSmartPointer<vtkCellArray>::New();
    m_surfaceScalars = vtkSmartPointer<vtkFloatArray>::New();
    m_surfacePoints->SetDataTypeToFloat();
    m_surfaceScalars->SetName("Height");
}

void VtkViewWidget::applyActiveActor()
{
    ActiveActorKind nextActorKind = ActiveActorKind::None;
    if (m_pointCloudData->GetNumberOfPoints() > 0)
    {
        nextActorKind = ActiveActorKind::PointCloud;
    }
    else if (m_surfaceData->GetNumberOfPoints() > 0)
    {
        nextActorKind = ActiveActorKind::Surface;
    }

    if (nextActorKind == m_activeActorKind)
    {
        return;
    }

    m_renderer->RemoveAllViewProps();
    m_pointPicker->InitializePickList();

    if (nextActorKind == ActiveActorKind::PointCloud)
    {
        m_pointPicker->AddPickList(m_pointCloudActor);
        m_renderer->AddActor(m_pointCloudActor);
    }
    else if (nextActorKind == ActiveActorKind::Surface)
    {
        m_pointPicker->AddPickList(m_surfaceActor);
        m_renderer->AddActor(m_surfaceActor);
    }

    m_activeActorKind = nextActorKind;

    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->ParallelProjectionOff();
}

bool VtkViewWidget::computeScalarRange(double& minValue, double& maxValue, const bool useWorldZ) const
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

        const double value = useWorldZ ? rangeFrameWorldZ(m_frame, index) : static_cast<double>(m_frame.zValues[index]);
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

void VtkViewWidget::updateHoverInfo(const QPoint& widgetPosition)
{
    if (!m_pointInspectionEnabled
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

void VtkViewWidget::scheduleRender(const bool allowEmpty)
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

void VtkViewWidget::beginInteractiveResize()
{
    m_resizeInProgress = true;
    emit hoverInfoChanged(QString());
    if (m_resizeSettledTimer != nullptr)
    {
        m_resizeSettledTimer->start();
    }
}

bool VtkViewWidget::hasRenderableContent() const noexcept
{
    return (m_pointCloudData != nullptr && m_pointCloudData->GetNumberOfPoints() > 0)
        || (m_surfaceData != nullptr && m_surfaceData->GetNumberOfPoints() > 0);
}

#include "VtkViewWidget.moc"
