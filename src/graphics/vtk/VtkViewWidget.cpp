#include "VtkViewWidget.h"

#include <QApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QVBoxLayout>
#include <QWheelEvent>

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
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>
#include <utility>

namespace
{
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX _Pragma("omp parallel for reduction(min:minValue) reduction(max:maxValue)")
#else
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
#endif

constexpr double kBackgroundRed = 0.11;
constexpr double kBackgroundGreen = 0.12;
constexpr double kBackgroundBlue = 0.14;

struct RenderProfiler
{
    bool enabled = qEnvironmentVariableIsSet("GRAPHICSENGINE_VTK_RENDER_PROFILE");
    std::uint64_t frames = 0;
    std::uint64_t renderMicros = 0;
};

RenderProfiler& renderProfiler()
{
    static RenderProfiler profiler;
    return profiler;
}

struct NearestPointResult
{
    vtkIdType pointId = -1;
    double point[3]{};
    double distance2 = std::numeric_limits<double>::max();
};

void updateNearest(const double x,
                   const double y,
                   const double z,
                   const vtkIdType pointId,
                   const std::array<double, 3>& anchor,
                   NearestPointResult& result) noexcept
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
    {
        return;
    }

    const double dx = x - anchor[0];
    const double dy = y - anchor[1];
    const double dz = z - anchor[2];
    const double distance2 = dx * dx + dy * dy + dz * dz;
    if (distance2 < result.distance2)
    {
        result.pointId = pointId;
        result.point[0] = x;
        result.point[1] = y;
        result.point[2] = z;
        result.distance2 = distance2;
    }
}

[[nodiscard]] NearestPointResult findNearestPoint(vtkPolyData* polyData,
                                                  const std::array<double, 3>& anchor)
{
    NearestPointResult result;
    if (polyData == nullptr || polyData->GetNumberOfPoints() <= 0 || polyData->GetPoints() == nullptr)
    {
        return result;
    }

    const vtkIdType pointCount = polyData->GetNumberOfPoints();
    if (auto* coordinates = vtkFloatArray::SafeDownCast(polyData->GetPoints()->GetData());
        coordinates != nullptr && coordinates->GetNumberOfComponents() == 3)
    {
        const float* pointData = coordinates->GetPointer(0);
        if (pointData == nullptr)
        {
            return result;
        }

#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel
        {
            NearestPointResult localResult;
#pragma omp for nowait
            for (vtkIdType pointId = 0; pointId < pointCount; ++pointId)
            {
                const vtkIdType tupleOffset = pointId * 3;
                updateNearest(static_cast<double>(pointData[tupleOffset]),
                              static_cast<double>(pointData[tupleOffset + 1]),
                              static_cast<double>(pointData[tupleOffset + 2]),
                              pointId,
                              anchor,
                              localResult);
            }
#pragma omp critical
            {
                if (localResult.distance2 < result.distance2)
                {
                    result = localResult;
                }
            }
        }
#else
        for (vtkIdType pointId = 0; pointId < pointCount; ++pointId)
        {
            const vtkIdType tupleOffset = pointId * 3;
            updateNearest(static_cast<double>(pointData[tupleOffset]),
                          static_cast<double>(pointData[tupleOffset + 1]),
                          static_cast<double>(pointData[tupleOffset + 2]),
                          pointId,
                          anchor,
                          result);
        }
#endif
        return result;
    }

    for (vtkIdType pointId = 0; pointId < pointCount; ++pointId)
    {
        double point[3]{};
        polyData->GetPoint(pointId, point);
        updateNearest(point[0], point[1], point[2], pointId, anchor, result);
    }
    return result;
}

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

[[nodiscard]] bool isSurfacePointRenderable(const RangeFrame& frame,
                                            const std::size_t index,
                                            const int x,
                                            const int y) noexcept
{
    if (!frame.validMask.empty() && frame.validMask[index] == 0U)
    {
        return false;
    }

    const double worldX = rangeFrameWorldX(frame, index, x);
    const double worldY = rangeFrameWorldY(frame, index, y);
    const double worldZ = rangeFrameWorldZ(frame, index);
    return std::isfinite(worldX) && std::isfinite(worldY) && std::isfinite(worldZ);
}

[[nodiscard]] bool isPointOnlyPolyData(vtkPolyData* polyData) noexcept
{
    return polyData != nullptr
        && polyData->GetNumberOfPoints() > 0
        && polyData->GetNumberOfPolys() == 0
        && polyData->GetNumberOfStrips() == 0
        && polyData->GetNumberOfLines() == 0;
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
    void mouseReleased(const QPoint& position);
    void pointerInteractionChanged(bool active);
    void cameraInteractionPulse();
    void resized();

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        m_pressPosition = event->position().toPoint();
        m_pressMoved = false;
        QVTKOpenGLNativeWidget::mousePressEvent(event);
        emit pointerInteractionChanged(true);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        QVTKOpenGLNativeWidget::mouseMoveEvent(event);
        if ((event->position().toPoint() - m_pressPosition).manhattanLength() > 3)
        {
            m_pressMoved = true;
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        const bool leftClickRelease = event->button() == Qt::LeftButton && !m_pressMoved;
        const QPoint releasePosition = event->position().toPoint();
        QVTKOpenGLNativeWidget::mouseReleaseEvent(event);
        emit pointerInteractionChanged(event->buttons() != Qt::NoButton);
        if (leftClickRelease && event->buttons() == Qt::NoButton)
        {
            emit mouseReleased(releasePosition);
        }
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QVTKOpenGLNativeWidget::resizeEvent(event);
        emit resized();
    }

    void wheelEvent(QWheelEvent* event) override
    {
        emit cameraInteractionPulse();
        QVTKOpenGLNativeWidget::wheelEvent(event);
        emit cameraInteractionPulse();
    }

    void leaveEvent(QEvent* event) override
    {
        QVTKOpenGLNativeWidget::leaveEvent(event);
        emit pointerInteractionChanged(false);
    }

private:
    QPoint m_pressPosition;
    bool m_pressMoved = false;
};
}

VtkViewWidget::VtkViewWidget(QWidget* parent)
    : QWidget(parent)
    , m_renderWindow(vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New())
    , m_renderer(vtkSmartPointer<vtkRenderer>::New())
    , m_pickMarkerRenderer(vtkSmartPointer<vtkRenderer>::New())
    , m_surfaceData(vtkSmartPointer<vtkPolyData>::New())
    , m_surfacePoints(vtkSmartPointer<vtkPoints>::New())
    , m_surfaceTriangles(vtkSmartPointer<vtkCellArray>::New())
    , m_surfaceScalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_surfaceMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_surfaceActor(vtkSmartPointer<vtkActor>::New())
    , m_pickMarkerData(vtkSmartPointer<vtkPolyData>::New())
    , m_pickMarkerPoints(vtkSmartPointer<vtkPoints>::New())
    , m_pickMarkerVerts(vtkSmartPointer<vtkCellArray>::New())
    , m_pickMarkerMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_pickMarkerActor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
    , m_pointPicker(vtkSmartPointer<vtkPointPicker>::New())
{
    initializeWidget();
}

void VtkViewWidget::clearData()
{
    m_surfaceData->Initialize();
    m_pointCloudPath.clear();
    invalidateSurfaceCache();
    m_renderer->RemoveAllViewProps();
    m_pointPicker->InitializePickList();
    m_activeActorKind = ActiveActorKind::None;
    m_initialCamera = {};
    clearPickInfo();
    scheduleRender(true);
}

void VtkViewWidget::setRangeFrame(const RangeFrame& frame)
{
    if (!frame.isValid())
    {
        throw std::invalid_argument("VtkViewWidget::setFrame received an invalid RangeFrame.");
    }

    if (isPointerInteractionActive() && hasRenderableContent())
    {
        return;
    }

    const bool shouldResetCamera = !hasRenderableContent();
    if (m_pointCloudPath.hasData() || m_activeActorKind == ActiveActorKind::PointCloud)
    {
        m_pointCloudPath.clear();
    }
    rebuildSurfacePipeline(frame);
    applyActiveActor();
    if (shouldResetCamera)
    {
        establishInitialCamera();
    }
    scheduleRender();
}

void VtkViewWidget::setRangeFrame(RangeFrame&& frame)
{
    setRangeFrame(static_cast<const RangeFrame&>(frame));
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

    applyPointCloudData(std::move(cloud));
}

void VtkViewWidget::applyPointCloudData(const PointCloudData& cloud)
{
    if (isPointerInteractionActive() && hasRenderableContent())
    {
        return;
    }

    const bool shouldResetCamera = !hasRenderableContent();
    rebuildPointCloudPipeline(cloud);
    applyActiveActor();
    if (shouldResetCamera)
    {
        establishInitialCamera();
    }
    scheduleRender();
}

void VtkViewWidget::applyPointCloudData(PointCloudData&& cloud)
{
    if (isPointerInteractionActive() && hasRenderableContent())
    {
        return;
    }

    const bool shouldResetCamera = !hasRenderableContent();
    rebuildPointCloudPipeline(std::move(cloud));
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

    if (isPointOnlyPolyData(polyData))
    {
        m_pointCloudPath.setPolyData(std::move(polyData));
        applyActiveActor();
        establishInitialCamera();
        scheduleRender();
        return;
    }

    if (m_pointCloudPath.hasData() || m_activeActorKind == ActiveActorKind::PointCloud)
    {
        m_pointCloudPath.clear();
    }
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
    if (m_pointInspectionEnabled == enabled)
    {
        return;
    }

    m_pointInspectionEnabled = enabled;
    m_pointPicker->InitializePickList();
    if (enabled)
    {
        if (m_activeActorKind == ActiveActorKind::PointCloud && m_pointCloudPath.hasData())
        {
            m_pointPicker->AddPickList(m_pointCloudPath.actor());
        }
        else if (m_activeActorKind == ActiveActorKind::Surface && m_surfaceData->GetNumberOfPoints() > 0)
        {
            m_pointPicker->AddPickList(m_surfaceActor);
        }
    }
    else
    {
        clearPickInfo();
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
    trackingWidget->setEnableHiDPI(false);
    trackingWidget->setCustomDevicePixelRatio(1.0);
    m_vtkWidget = trackingWidget;
    m_layout->addWidget(m_vtkWidget);
    m_resizeSettledTimer = new QTimer(this);
    m_resizeSettledTimer->setSingleShot(true);
    m_resizeSettledTimer->setInterval(120);
    m_interactionSettledTimer = new QTimer(this);
    m_interactionSettledTimer->setSingleShot(true);
    m_interactionSettledTimer->setInterval(120);

    m_vtkWidget->setRenderWindow(m_renderWindow);
    m_renderWindow->SetNumberOfLayers(2);
    m_renderWindow->AddRenderer(m_renderer);
    m_renderWindow->AddRenderer(m_pickMarkerRenderer);
    m_renderWindow->SetMultiSamples(0);

    m_renderer->SetLayer(0);
    m_renderer->SetBackground(kBackgroundRed, kBackgroundGreen, kBackgroundBlue);
    m_pickMarkerRenderer->SetLayer(1);
    m_pickMarkerRenderer->InteractiveOff();
    m_pickMarkerRenderer->SetBackgroundAlpha(0.0);
    m_pickMarkerRenderer->SetActiveCamera(m_renderer->GetActiveCamera());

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

    vtkIdType pickMarkerId = 0;
    m_pickMarkerPoints->SetDataTypeToDouble();
    m_pickMarkerPoints->SetNumberOfPoints(1);
    m_pickMarkerPoints->SetPoint(0, 0.0, 0.0, 0.0);
    m_pickMarkerVerts->InsertNextCell(1, &pickMarkerId);
    m_pickMarkerData->SetPoints(m_pickMarkerPoints);
    m_pickMarkerData->SetVerts(m_pickMarkerVerts);
    m_pickMarkerMapper->SetInputData(m_pickMarkerData);
    m_pickMarkerMapper->ScalarVisibilityOff();
    m_pickMarkerActor->SetMapper(m_pickMarkerMapper);
    m_pickMarkerActor->GetProperty()->SetRepresentationToPoints();
    m_pickMarkerActor->GetProperty()->SetPointSize(18.0);
    m_pickMarkerActor->GetProperty()->SetColor(1.0, 0.0, 0.0);
    m_pickMarkerActor->GetProperty()->LightingOff();
    m_pickMarkerActor->PickableOff();
    m_pickMarkerActor->UseBoundsOff();
    m_pickMarkerActor->VisibilityOff();
    m_pickMarkerRenderer->AddActor(m_pickMarkerActor);

    connect(trackingWidget, &TrackingVtkWidget::mouseReleased, this, [this](const QPoint& position)
    {
        updatePickInfo(position);
    });
    connect(trackingWidget, &TrackingVtkWidget::pointerInteractionChanged, this, [this](const bool active)
    {
        m_pointerInteractionActive = active;
        if (active)
        {
            if (m_interactionSettledTimer != nullptr)
            {
                m_interactionSettledTimer->stop();
            }
        }
        else
        {
            scheduleRender();
        }
    });
    connect(trackingWidget, &TrackingVtkWidget::cameraInteractionPulse, this, [this]()
    {
        beginTransientCameraInteraction();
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
    connect(m_interactionSettledTimer, &QTimer::timeout, this, [this]()
    {
        finishTransientCameraInteraction();
    });

    applyActiveActor();
}

void VtkViewWidget::rebuildSurfacePipeline(const RangeFrame& frame)
{
    const std::size_t expectedPoints = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    const bool hasValidMask = !frame.validMask.empty();
    const bool usesExplicitCoordinates = !frame.xValues.empty() || !frame.yValues.empty();

    bool topologyChanged = m_surfaceCacheWidth != frame.width
        || m_surfaceCacheHeight != frame.height
        || m_surfaceCacheHasValidMask != hasValidMask
        || m_surfaceCacheUsesExplicitCoordinates != usesExplicitCoordinates
        || m_surfacePointIds.size() != expectedPoints
        || m_surfacePoints == nullptr
        || m_surfaceTriangles == nullptr
        || m_surfaceScalars == nullptr;

    if (!topologyChanged && hasValidMask)
    {
        topologyChanged = (m_surfaceValidMask != frame.validMask);
    }

    if (topologyChanged)
    {
        m_surfacePoints = vtkSmartPointer<vtkPoints>::New();
        m_surfaceTriangles = vtkSmartPointer<vtkCellArray>::New();
        m_surfaceScalars = vtkSmartPointer<vtkFloatArray>::New();
        m_surfacePoints->SetDataTypeToFloat();
        m_surfaceScalars->SetName("Height");
        m_surfacePoints->Allocate(static_cast<vtkIdType>(expectedPoints));
        m_surfaceScalars->Allocate(static_cast<vtkIdType>(expectedPoints));
        m_surfacePointIds.assign(expectedPoints, -1);
        m_surfaceValidIndices.clear();
        m_surfaceValidIndices.reserve(expectedPoints);
    }

    bool foundValue = false;
    double minValue = std::numeric_limits<double>::max();
    double maxValue = std::numeric_limits<double>::lowest();

    if (topologyChanged)
    {
        for (int y = 0; y < frame.height; ++y)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                if (!isSurfacePointRenderable(frame, index, x, y))
                {
                    continue;
                }

                const double worldX = rangeFrameWorldX(frame, index, x);
                const double worldY = rangeFrameWorldY(frame, index, y);
                const double worldZ = rangeFrameWorldZ(frame, index);

                const vtkIdType pointId = m_surfacePoints->InsertNextPoint(worldX, worldY, worldZ);
                m_surfaceScalars->InsertNextValue(static_cast<float>(worldZ));
                m_surfacePointIds[index] = pointId;
                m_surfaceValidIndices.push_back(index);
                minValue = std::min(minValue, worldZ);
                maxValue = std::max(maxValue, worldZ);
                foundValue = true;
            }
        }

        // Rebuild triangles only when topology changed
        for (int y = 0; y < frame.height - 1; ++y)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            const std::size_t nextRowOffset = rowOffset + static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width - 1; ++x)
            {
                const std::size_t index00 = rowOffset + static_cast<std::size_t>(x);
                const std::size_t index10 = index00 + 1U;
                const std::size_t index01 = nextRowOffset + static_cast<std::size_t>(x);
                const std::size_t index11 = index01 + 1U;

                const vtkIdType p00 = m_surfacePointIds[index00];
                const vtkIdType p10 = m_surfacePointIds[index10];
                const vtkIdType p01 = m_surfacePointIds[index01];
                const vtkIdType p11 = m_surfacePointIds[index11];

                if (p00 >= 0 && p10 >= 0 && p11 >= 0)
                {
                    const std::array<vtkIdType, 3> triangleA{p00, p10, p11};
                    m_surfaceTriangles->InsertNextCell(3, triangleA.data());
                }

                if (p00 >= 0 && p11 >= 0 && p01 >= 0)
                {
                    const std::array<vtkIdType, 3> triangleB{p00, p11, p01};
                    m_surfaceTriangles->InsertNextCell(3, triangleB.data());
                }
            }
        }

        m_surfaceCacheWidth = frame.width;
        m_surfaceCacheHeight = frame.height;
        m_surfaceCacheHasValidMask = hasValidMask;
        m_surfaceCacheUsesExplicitCoordinates = usesExplicitCoordinates;
        m_surfaceValidMask = frame.validMask;
    }
    else
    {
        const vtkIdType validPointCount = static_cast<vtkIdType>(m_surfaceValidIndices.size());
        auto* pointCoordinates = vtkFloatArray::SafeDownCast(m_surfacePoints->GetData());
        float* pointData = pointCoordinates != nullptr
            ? pointCoordinates->WritePointer(0, validPointCount * 3)
            : nullptr;
        float* scalarData = m_surfaceScalars->WritePointer(0, validPointCount);
        const int width = frame.width;

        if (pointData != nullptr && scalarData != nullptr)
        {
            GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
            for (vtkIdType pointId = 0; pointId < validPointCount; ++pointId)
            {
                const std::size_t index = m_surfaceValidIndices[static_cast<std::size_t>(pointId)];
                const int x = static_cast<int>(index % static_cast<std::size_t>(width));
                const int y = static_cast<int>(index / static_cast<std::size_t>(width));
                const double worldX = rangeFrameWorldX(frame, index, x);
                const double worldY = rangeFrameWorldY(frame, index, y);
                const double worldZ = rangeFrameWorldZ(frame, index);
                const vtkIdType tupleOffset = pointId * 3;

                pointData[tupleOffset] = static_cast<float>(worldX);
                pointData[tupleOffset + 1] = static_cast<float>(worldY);
                pointData[tupleOffset + 2] = static_cast<float>(worldZ);
                scalarData[pointId] = static_cast<float>(worldZ);
                minValue = std::min(minValue, worldZ);
                maxValue = std::max(maxValue, worldZ);
            }

            foundValue = validPointCount > 0;
        }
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
    updatePickMarkerFromActiveData();
}

void VtkViewWidget::rebuildPointCloudPipeline(const PointCloudData& cloud)
{
    m_pointCloudPath.setPointCloud(cloud);
    updatePickMarkerFromActiveData();
}

void VtkViewWidget::rebuildPointCloudPipeline(PointCloudData&& cloud)
{
    m_pointCloudPath.setPointCloud(std::move(cloud));
    updatePickMarkerFromActiveData();
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX

void VtkViewWidget::invalidateSurfaceCache()
{
    m_surfacePointIds.clear();
    m_surfaceValidIndices.clear();
    m_surfaceValidMask.clear();
    m_surfaceCacheWidth = 0;
    m_surfaceCacheHeight = 0;
    m_surfaceCacheHasValidMask = false;
    m_surfaceCacheUsesExplicitCoordinates = false;
    m_surfacePoints = vtkSmartPointer<vtkPoints>::New();
    m_surfaceTriangles = vtkSmartPointer<vtkCellArray>::New();
    m_surfaceScalars = vtkSmartPointer<vtkFloatArray>::New();
    m_surfacePoints->SetDataTypeToFloat();
    m_surfaceScalars->SetName("Height");
}

bool VtkViewWidget::isPointerInteractionActive() const noexcept
{
    return m_pointerInteractionActive
        || (m_vtkWidget != nullptr
            && m_vtkWidget->underMouse()
            && QApplication::mouseButtons() != Qt::NoButton);
}

void VtkViewWidget::applyActiveActor()
{
    ActiveActorKind nextActorKind = ActiveActorKind::None;
    if (m_pointCloudPath.hasData())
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

    clearPickInfo();
    m_renderer->RemoveAllViewProps();
    m_pointPicker->InitializePickList();

    if (nextActorKind == ActiveActorKind::PointCloud)
    {
        if (m_pointInspectionEnabled)
        {
            m_pointPicker->AddPickList(m_pointCloudPath.actor());
        }
        m_renderer->AddActor(m_pointCloudPath.actor());
    }
    else if (nextActorKind == ActiveActorKind::Surface)
    {
        if (m_pointInspectionEnabled)
        {
            m_pointPicker->AddPickList(m_surfaceActor);
        }
        m_renderer->AddActor(m_surfaceActor);
    }

    m_activeActorKind = nextActorKind;

    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->ParallelProjectionOff();
}

void VtkViewWidget::updatePickInfo(const QPoint& widgetPosition)
{
    if (!m_pointInspectionEnabled
        || m_pointerInteractionActive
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
        clearPickInfo();
        return;
    }

    const vtkIdType pointId = m_pointPicker->GetPointId();
    vtkPolyData* activeData = nullptr;
    if (m_pointCloudPath.hasData())
    {
        activeData = m_pointCloudPath.polyData();
    }
    else if (m_surfaceData->GetNumberOfPoints() > 0)
    {
        activeData = m_surfaceData;
    }

    if (activeData == nullptr || pointId < 0 || pointId >= activeData->GetNumberOfPoints())
    {
        clearPickInfo();
        return;
    }

    double point[3]{};
    activeData->GetPoint(pointId, point);
    setPickMarker(pointId, m_activeActorKind, point);

    const QString detail = pickInfoText(activeData, pointId, point);
    if (m_pickInfoText == detail)
    {
        return;
    }

    m_pickInfoText = detail;
    emit hoverInfoChanged(detail);
}

void VtkViewWidget::clearPickInfo()
{
    const bool hadPickMarker = m_hasPickMarker;
    m_hasPickMarker = false;
    m_pickMarkerPointId = -1;
    m_pickMarkerActorKind = ActiveActorKind::None;
    m_pickMarkerPosition = {};
    if (m_pickMarkerActor != nullptr)
    {
        m_pickMarkerActor->VisibilityOff();
    }

    if (m_pickInfoText.isEmpty())
    {
        if (hadPickMarker)
        {
            scheduleRender(true);
        }
        return;
    }

    m_pickInfoText.clear();
    emit hoverInfoChanged(QString());
    if (hadPickMarker)
    {
        scheduleRender(true);
    }
}

void VtkViewWidget::setPickMarker(const vtkIdType pointId,
                                  const ActiveActorKind actorKind,
                                  const double point[3])
{
    if (m_pickMarkerPoints == nullptr || m_pickMarkerActor == nullptr)
    {
        return;
    }

    m_pickMarkerPointId = pointId;
    m_pickMarkerActorKind = actorKind;
    m_hasPickMarker = true;
    m_pickMarkerPosition = {point[0], point[1], point[2]};
    m_pickMarkerPoints->SetPoint(0, point);
    m_pickMarkerPoints->Modified();
    m_pickMarkerData->Modified();
    m_pickMarkerActor->VisibilityOn();
    scheduleRender(true);
}

void VtkViewWidget::updatePickMarkerFromActiveData()
{
    if (!m_hasPickMarker || m_pickMarkerPointId < 0 || m_pickMarkerActorKind != m_activeActorKind)
    {
        return;
    }

    vtkPolyData* activeData = nullptr;
    if (m_pickMarkerActorKind == ActiveActorKind::PointCloud && m_pointCloudPath.hasData())
    {
        activeData = m_pointCloudPath.polyData();
    }
    else if (m_pickMarkerActorKind == ActiveActorKind::Surface && m_surfaceData->GetNumberOfPoints() > 0)
    {
        activeData = m_surfaceData;
    }

    if (activeData == nullptr)
    {
        return;
    }

    const NearestPointResult nearest = findNearestPoint(activeData, m_pickMarkerPosition);
    if (nearest.pointId < 0)
    {
        return;
    }

    setPickMarker(nearest.pointId, m_pickMarkerActorKind, nearest.point);

    const QString detail = pickInfoText(activeData, nearest.pointId, nearest.point);
    if (m_pickInfoText == detail)
    {
        return;
    }

    m_pickInfoText = detail;
    emit hoverInfoChanged(detail);
}

QString VtkViewWidget::pickInfoText(vtkPolyData* activeData, const vtkIdType pointId, const double point[3]) const
{
    QString detail = tr("Point %1  X %2  Y %3  Z %4")
        .arg(pointId)
        .arg(point[0], 0, 'f', 3)
        .arg(point[1], 0, 'f', 3)
        .arg(point[2], 0, 'f', 3);

    if (activeData == nullptr || activeData->GetPointData() == nullptr)
    {
        return detail;
    }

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

    return detail;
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

        if (!allowEmpty && isPointerInteractionActive())
        {
            if (m_interactionSettledTimer != nullptr)
            {
                m_interactionSettledTimer->start();
            }
            return;
        }

        RenderProfiler& profiler = renderProfiler();
        QElapsedTimer renderTimer;
        if (profiler.enabled)
        {
            renderTimer.start();
        }

        m_renderWindow->Render();

        if (profiler.enabled)
        {
            profiler.renderMicros += static_cast<std::uint64_t>(renderTimer.nsecsElapsed() / 1000);
            ++profiler.frames;
            if ((profiler.frames % 30U) == 0U)
            {
                const double avgRenderMs = static_cast<double>(profiler.renderMicros) / 1000.0 / static_cast<double>(profiler.frames);
                qInfo().noquote() << QStringLiteral("[VtkRenderProfile] frames=%1 avgRenderMs=%2")
                    .arg(profiler.frames)
                    .arg(avgRenderMs, 0, 'f', 3);
            }
        }
    });
}

void VtkViewWidget::beginInteractiveResize()
{
    m_resizeInProgress = true;
    if (m_resizeSettledTimer != nullptr)
    {
        m_resizeSettledTimer->start();
    }
}

void VtkViewWidget::beginTransientCameraInteraction()
{
    m_pointerInteractionActive = true;
    if (m_interactionSettledTimer != nullptr)
    {
        m_interactionSettledTimer->start();
    }
}

void VtkViewWidget::finishTransientCameraInteraction()
{
    if (QApplication::mouseButtons() == Qt::NoButton)
    {
        m_pointerInteractionActive = false;
        scheduleRender();
    }
}

bool VtkViewWidget::hasRenderableContent() const noexcept
{
    return m_pointCloudPath.hasData()
        || (m_surfaceData != nullptr && m_surfaceData->GetNumberOfPoints() > 0);
}

#include "VtkViewWidget.moc"
