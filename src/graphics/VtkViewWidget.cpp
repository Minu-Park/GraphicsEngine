#include "VtkViewWidget.h"

#include <QApplication>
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
#include <vtkPointGaussianMapper.h>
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
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>
#include <utility>

namespace
{
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX _Pragma("omp parallel for reduction(min:minValue) reduction(max:maxValue)")
#else
#define GRAPHICSENGINE_OMP_PARALLEL_FOR
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
#endif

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
    void mouseMoved(const QPoint& position, Qt::MouseButtons buttons);
    void pointerInteractionChanged(bool active);
    void cameraInteractionPulse();
    void pointerLeft();
    void resized();

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        QVTKOpenGLNativeWidget::mousePressEvent(event);
        emit pointerInteractionChanged(true);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        QVTKOpenGLNativeWidget::mouseMoveEvent(event);
        emit mouseMoved(event->position().toPoint(), event->buttons());
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        QVTKOpenGLNativeWidget::mouseReleaseEvent(event);
        emit pointerInteractionChanged(event->buttons() != Qt::NoButton);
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
    , m_pointCloudCoordinates(vtkSmartPointer<vtkFloatArray>::New())
    , m_pointCloudColors(vtkSmartPointer<vtkUnsignedCharArray>::New())
    , m_surfaceMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_pointCloudMapper(vtkSmartPointer<vtkPointGaussianMapper>::New())
    , m_surfaceActor(vtkSmartPointer<vtkActor>::New())
    , m_pointCloudActor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
    , m_pointPicker(vtkSmartPointer<vtkPointPicker>::New())
{
    initializeWidget();
}

void VtkViewWidget::clearData()
{
    m_surfaceData->Initialize();
    m_pointCloudData->Initialize();
    invalidateSurfaceCache();
    invalidatePointCloudCache();
    m_renderer->RemoveAllViewProps();
    m_pointPicker->InitializePickList();
    m_activeActorKind = ActiveActorKind::None;
    m_initialCamera = {};
    emit hoverInfoChanged(QString());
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
    if (m_pointCloudData->GetNumberOfPoints() > 0
        || m_pointCloudCachePointCount != 0U
        || m_activeActorKind == ActiveActorKind::PointCloud)
    {
        m_pointCloudData->Initialize();
        invalidatePointCloudCache();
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

    applyPointCloudData(cloud);
}

void VtkViewWidget::applyPointCloudData(const PointCloudData& cloud)
{
    if (isPointerInteractionActive() && hasRenderableContent())
    {
        return;
    }

    const bool shouldResetCamera = !hasRenderableContent();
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

    if (isPointOnlyPolyData(polyData))
    {
        m_pointCloudData = polyData;
        m_pointCloudCachePointCount = 0;
        m_pointCloudCacheHasRgb = false;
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

        applyActiveActor();
        establishInitialCamera();
        scheduleRender();
        return;
    }

    if (m_pointCloudData->GetNumberOfPoints() > 0
        || m_pointCloudCachePointCount != 0U
        || m_activeActorKind == ActiveActorKind::PointCloud)
    {
        m_pointCloudData->Initialize();
        invalidatePointCloudCache();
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
    m_interactionSettledTimer = new QTimer(this);
    m_interactionSettledTimer->setSingleShot(true);
    m_interactionSettledTimer->setInterval(120);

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

    // Enable better performance for large point clouds
    m_pointCloudMapper->SetInputData(m_pointCloudData);
    m_pointCloudMapper->SetColorModeToDirectScalars();
    m_pointCloudMapper->InterpolateScalarsBeforeMappingOff();
    m_pointCloudMapper->SetScaleFactor(0.0);
    m_pointCloudMapper->EmissiveOn();

    m_pointCloudActor->SetMapper(m_pointCloudMapper);
    m_pointCloudActor->GetProperty()->SetRepresentationToPoints();
    m_pointCloudActor->GetProperty()->SetPointSize(1.0);
    m_pointCloudActor->GetProperty()->LightingOff();

    connect(trackingWidget, &TrackingVtkWidget::mouseMoved, this, [this](const QPoint& position, const Qt::MouseButtons buttons)
    {
        updateHoverInfo(position, buttons);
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
            emit hoverInfoChanged(QString());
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

    // Topology is considered changed if resolution or mask presence changes.
    // Specific point-level topology changes are handled below during the update loop if necessary.
    bool topologyChanged = m_surfaceCacheWidth != frame.width
        || m_surfaceCacheHeight != frame.height
        || m_surfaceCacheHasValidMask != hasValidMask
        || m_surfacePointIds.size() != expectedPoints
        || m_surfacePoints == nullptr
        || m_surfaceTriangles == nullptr
        || m_surfaceScalars == nullptr;

    if (!topologyChanged)
    {
        // Check if any point's renderable status changed (e.g., mask value changed).
        // If it did, we must rebuild the triangles.
        for (int y = 0; y < frame.height; ++y)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                const bool renderable = isSurfacePointRenderable(frame, index, x, y);
                const bool cachedRenderable = m_surfacePointIds[index] >= 0;
                if (renderable != cachedRenderable)
                {
                    topologyChanged = true;
                    goto topologyCheckDone;
                }
            }
        }
    }
topologyCheckDone:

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
}

void VtkViewWidget::rebuildPointCloudPipeline(const PointCloudData& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasValidMask = !cloud.validMask.empty();
    const bool hasRgb = cloud.rgb.size() >= pointCount * 3U;
    const bool topologyChanged = m_pointCloudCachePointCount != pointCount
        || m_pointCloudCacheHasRgb != hasRgb
        || m_pointCloudPoints == nullptr
        || m_pointCloudCoordinates == nullptr
        || m_pointCloudColors == nullptr;

    if (topologyChanged)
    {
        const vtkIdType visiblePointCount = static_cast<vtkIdType>(pointCount);

        m_pointCloudCoordinates->SetName("XYZ");
        m_pointCloudCoordinates->SetNumberOfComponents(3);
        m_pointCloudCoordinates->SetNumberOfTuples(visiblePointCount);
        m_pointCloudPoints->SetData(m_pointCloudCoordinates);

        m_pointCloudColors->SetName("RGB");
        m_pointCloudColors->SetNumberOfComponents(3);
        if (hasRgb)
        {
            m_pointCloudColors->SetNumberOfTuples(visiblePointCount);
            m_pointCloudData->GetPointData()->SetScalars(m_pointCloudColors);
        }
        else
        {
            m_pointCloudColors->SetNumberOfTuples(0);
            m_pointCloudData->GetPointData()->SetScalars(nullptr);
        }

        m_pointCloudData->SetPoints(m_pointCloudPoints);
        m_pointCloudCachePointCount = pointCount;
        m_pointCloudCacheHasRgb = hasRgb;
    }

    if (!hasValidMask)
    {
        if (pointCount > 0U)
        {
            std::memcpy(m_pointCloudCoordinates->WritePointer(0, static_cast<vtkIdType>(pointCount * 3U)),
                        cloud.xyz.data(),
                        pointCount * 3U * sizeof(float));
            if (hasRgb)
            {
                std::memcpy(m_pointCloudColors->WritePointer(0, static_cast<vtkIdType>(pointCount * 3U)),
                            cloud.rgb.data(),
                            pointCount * 3U * sizeof(std::uint8_t));
            }
        }
    }
    else
    {
        float* coordinateData = m_pointCloudCoordinates->WritePointer(
            0,
            static_cast<vtkIdType>(pointCount * 3U));
        unsigned char* colorData = hasRgb
            ? m_pointCloudColors->WritePointer(0, static_cast<vtkIdType>(pointCount * 3U))
            : nullptr;
        const float nan = std::numeric_limits<float>::quiet_NaN();

        const vtkIdType pointCountSigned = static_cast<vtkIdType>(pointCount);

        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (vtkIdType pointId = 0; pointId < pointCountSigned; ++pointId)
        {
            const std::size_t index = static_cast<std::size_t>(pointId);
            const bool valid = cloud.validMask[index] != 0U;
            coordinateData[index * 3U] = valid ? cloud.xyz[index * 3U] : nan;
            coordinateData[index * 3U + 1U] = valid ? cloud.xyz[index * 3U + 1U] : nan;
            coordinateData[index * 3U + 2U] = valid ? cloud.xyz[index * 3U + 2U] : nan;
            if (colorData != nullptr)
            {
                colorData[index * 3U] = valid ? cloud.rgb[index * 3U] : 0U;
                colorData[index * 3U + 1U] = valid ? cloud.rgb[index * 3U + 1U] : 0U;
                colorData[index * 3U + 2U] = valid ? cloud.rgb[index * 3U + 2U] : 0U;
            }
        }
    }

    m_pointCloudCoordinates->Modified();
    m_pointCloudPoints->Modified();
    if (topologyChanged)
    {
        m_pointCloudData->Modified();
    }
    if (hasRgb)
    {
        m_pointCloudColors->Modified();
    }
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
#undef GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX

void VtkViewWidget::invalidateSurfaceCache()
{
    m_surfacePointIds.clear();
    m_surfaceValidIndices.clear();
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

void VtkViewWidget::invalidatePointCloudCache()
{
    m_pointCloudCachePointCount = 0;
    m_pointCloudCacheHasRgb = false;
    m_pointCloudPoints = vtkSmartPointer<vtkPoints>::New();
    m_pointCloudCoordinates = vtkSmartPointer<vtkFloatArray>::New();
    m_pointCloudColors = vtkSmartPointer<vtkUnsignedCharArray>::New();
    m_pointCloudCoordinates->SetName("XYZ");
    m_pointCloudCoordinates->SetNumberOfComponents(3);
    m_pointCloudPoints->SetData(m_pointCloudCoordinates);
    m_pointCloudColors->SetName("RGB");
    m_pointCloudColors->SetNumberOfComponents(3);
    m_pointCloudData->SetPoints(m_pointCloudPoints);
    m_pointCloudData->GetPointData()->SetScalars(nullptr);
    m_pointCloudActor->VisibilityOn();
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

void VtkViewWidget::updateHoverInfo(const QPoint& widgetPosition, const Qt::MouseButtons buttons)
{
    if (!m_pointInspectionEnabled
        || buttons != Qt::NoButton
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

        if (!allowEmpty && isPointerInteractionActive())
        {
            if (m_interactionSettledTimer != nullptr)
            {
                m_interactionSettledTimer->start();
            }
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

void VtkViewWidget::beginTransientCameraInteraction()
{
    m_pointerInteractionActive = true;
    emit hoverInfoChanged(QString());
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
    return (m_pointCloudData != nullptr && m_pointCloudData->GetNumberOfPoints() > 0)
        || (m_surfaceData != nullptr && m_surfaceData->GetNumberOfPoints() > 0);
}

#include "VtkViewWidget.moc"
