#include "data/detail/GraphicsRangePointIdentity.h"
#include "graphics/LengthReadout.h"
#include "graphics/PresentationCompletion.h"
#include "engine/GraphicsDiagnosticBuffers.h"
#include "ScreenProjectedInteractorStyle.h"
#include "VtkViewWidget.h"

#include <QDebug>
#include <QStringList>
#include <QElapsedTimer>
#include <QMouseEvent>
#include <QPointer>
#include <QResizeEvent>
#include <QVBoxLayout>

#include <QVTKOpenGLNativeWidget.h>

#include <vtkActor.h>
#include <vtkActor2D.h>
#include <vtkCamera.h>
#include <vtkCallbackCommand.h>
#include <vtkCellArray.h>
#include <vtkCommand.h>
#include <vtkDataArray.h>
#include <vtkFloatArray.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkLookupTable.h>
#include <vtkNew.h>
#include <vtkObject.h>
#include <vtkPolyDataMapper2D.h>
#include <vtkPointData.h>
#include <vtkPointPicker.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkProperty.h>
#include <vtkProperty2D.h>
#include <vtkRenderer.h>
#include <vtkTransform.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>
#include <utility>

namespace
{
constexpr double kBackgroundRed = 0.11;
constexpr double kBackgroundGreen = 0.12;
constexpr double kBackgroundBlue = 0.14;
constexpr int kPickMarkerSegments = 36;
constexpr double kPickMarkerOuterRadiusPx = 6.0;
constexpr double kPickMarkerHaloRadiusPx = 4.0;
constexpr double kPickMarkerCoreRadiusPx = 2.35;
constexpr double kPi = 3.14159265358979323846;

[[nodiscard]] double vectorNorm(const std::array<double, 3>& value) noexcept
{
    return std::sqrt(value[0] * value[0]
                   + value[1] * value[1]
                   + value[2] * value[2]);
}

[[nodiscard]] std::array<double, 3> normalizedVector(const std::array<double, 3>& value) noexcept
{
    const double norm = vectorNorm(value);
    if (norm <= std::numeric_limits<double>::epsilon())
    {
        return {0.0, 0.0, 0.0};
    }

    return {value[0] / norm, value[1] / norm, value[2] / norm};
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

void initializePickMarkerDisk(vtkPolyData* data)
{
    if (data == nullptr)
    {
        return;
    }

    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToFloat();
    points->SetNumberOfPoints(kPickMarkerSegments + 1);

    auto triangles = vtkSmartPointer<vtkCellArray>::New();
    for (int segment = 0; segment < kPickMarkerSegments; ++segment)
    {
        const vtkIdType triangle[3] = {
            0,
            static_cast<vtkIdType>(segment + 1),
            static_cast<vtkIdType>(((segment + 1) % kPickMarkerSegments) + 1)
        };
        triangles->InsertNextCell(3, triangle);
    }

    data->SetPoints(points);
    data->SetPolys(triangles);
}

void updatePickMarkerDisk(vtkPolyData* data,
                          const double centerX,
                          const double centerY,
                          const double radius)
{
    if (data == nullptr || data->GetPoints() == nullptr)
    {
        return;
    }

    vtkPoints* points = data->GetPoints();
    points->SetPoint(0, centerX, centerY, 0.0);
    for (int segment = 0; segment < kPickMarkerSegments; ++segment)
    {
        const double angle = (2.0 * kPi * static_cast<double>(segment))
            / static_cast<double>(kPickMarkerSegments);
        points->SetPoint(segment + 1,
                         centerX + std::cos(angle) * radius,
                         centerY + std::sin(angle) * radius,
                         0.0);
    }
    points->Modified();
    data->Modified();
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
    void resized();

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        m_pressPosition = event->position().toPoint();
        m_pressMoved = false;
        QVTKOpenGLNativeWidget::mousePressEvent(event);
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
    , m_renderStartCallback(vtkSmartPointer<vtkCallbackCommand>::New())
    , m_pickMarkerOuterData(vtkSmartPointer<vtkPolyData>::New())
    , m_pickMarkerHaloData(vtkSmartPointer<vtkPolyData>::New())
    , m_pickMarkerCoreData(vtkSmartPointer<vtkPolyData>::New())
    , m_pickMarkerOuterMapper(vtkSmartPointer<vtkPolyDataMapper2D>::New())
    , m_pickMarkerHaloMapper(vtkSmartPointer<vtkPolyDataMapper2D>::New())
    , m_pickMarkerCoreMapper(vtkSmartPointer<vtkPolyDataMapper2D>::New())
    , m_pickMarkerOuterActor(vtkSmartPointer<vtkActor2D>::New())
    , m_pickMarkerHaloActor(vtkSmartPointer<vtkActor2D>::New())
    , m_pickMarkerActor(vtkSmartPointer<vtkActor2D>::New())
    , m_pointPicker(vtkSmartPointer<vtkPointPicker>::New())
{
    initializeWidget();
}

VtkViewWidget::~VtkViewWidget()
{
    cancelTargetObservations();
}

void VtkViewWidget::clearData()
{
    cancelTargetObservations();
    m_surfacePath.clear();
    m_pointCloudPath.clear();
    m_renderer->RemoveAllViewProps();
    m_activeActorKind = ActiveActorKind::None;
    syncPickList();
    m_initialCamera = {};
    m_initialViewHint.reset();
    // clearData() is the "no source is connected" state, so the grid-derived
    // projection goes with it: a later unrelated payload must not inherit the
    // reflection of a previous file. GraphicsViewer re-applies the projection
    // whenever it presents a 3D payload, and always before that payload's data.
    m_screenProjection = {};
    m_screenProjectionInitialized = false;
    applyScreenProjectionMatrix();
    if (m_interactorStyle != nullptr)
    {
        m_interactorStyle->setScreenProjection(m_screenProjection);
    }
    m_surfacePath.setScreenReflected(false);
    m_pointCloudSource.reset();
    m_pointCloudRowStarts.clear();
    clearPickInfo();
    m_contributionTracker.clearPending(
        m_paintCounters.get(),
        graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
    scheduleRender(true);
    flushTargetObservations();
}

void VtkViewWidget::setScalarImage(
    const GraphicsImage& image, const std::uint64_t conversionRevision)
{
    const bool shouldResetCamera = !hasRenderableContent();
    m_pointCloudPath.clear();
    m_pointCloudSource.reset();
    m_pointCloudRowStarts.clear();
    m_surfacePath.setScalarImage(image);
    m_readoutUnits = {};
    updatePickMarkerFromActiveData();
    applyActiveActor();
    finishGeometryUpdate(shouldResetCamera, conversionRevision);
}

void VtkViewWidget::setPreparedRange(
    RangeSurfaceGeometry&& geometry, const RangeFrame* source, const std::uint64_t conversionRevision)
{
    if (!geometry.topology) return;
    const bool shouldResetCamera = !hasRenderableContent();
    if (m_pointCloudPath.hasData() || m_activeActorKind == ActiveActorKind::PointCloud)
        m_pointCloudPath.clear();
    m_surfacePath.setPreparedRange(std::move(geometry));
    m_readoutUnits = rangeReadoutUnits(source);
    updatePickMarkerFromActiveData();
    applyActiveActor();
    finishGeometryUpdate(shouldResetCamera, conversionRevision);
}

void VtkViewWidget::setRangeFrame(
    const RangeFrame& frame, const std::uint64_t conversionRevision)
{
    if (!frame.isValid())
    {
        qWarning("VtkViewWidget::setRangeFrame received an invalid RangeFrame.");
        return;
    }

    const bool shouldResetCamera = !hasRenderableContent();
    if (m_pointCloudPath.hasData() || m_activeActorKind == ActiveActorKind::PointCloud)
    {
        m_pointCloudPath.clear();
    }
    m_surfacePath.setRangeFrame(frame);
    m_readoutUnits = rangeReadoutUnits(&frame);
    updatePickMarkerFromActiveData();
    applyActiveActor();
    finishGeometryUpdate(shouldResetCamera, conversionRevision);
    static const bool diagnoseSurface = qEnvironmentVariableIsSet("GRAPHICSENGINE_SURFACE_DIAGNOSTICS");
    if (diagnoseSurface) {
        auto* actor = m_surfacePath.actor();
        auto* camera = m_renderer->GetActiveCamera();
        const auto vectorText = [](const double* values, int count) {
            QStringList result;
            for (int i = 0; i < count; ++i) result.push_back(QString::number(values[i], 'g', 17));
            return result.join(',');
        };
        qInfo().noquote() << "[SurfaceDiagnostic] frameId=" << QString::fromStdString(frame.frameId)
            << "PixelGrid=" << frame.usesPixelGridXY()
            << "points=" << m_surfacePath.polyData()->GetNumberOfPoints()
            << "meshBounds=" << vectorText(m_surfacePath.polyData()->GetBounds(), 6)
            << "actorBounds=" << vectorText(actor->GetBounds(), 6)
            << "actorScale=" << vectorText(actor->GetScale(), 3)
            << "cameraPosition=" << vectorText(camera->GetPosition(), 3)
            << "cameraFocalPoint=" << vectorText(camera->GetFocalPoint(), 3)
            << "cameraViewUp=" << vectorText(camera->GetViewUp(), 3)
            << "parallel=" << camera->GetParallelProjection()
            << "parallelScale=" << camera->GetParallelScale()
            << "viewAngle=" << camera->GetViewAngle()
            << "clipping=" << vectorText(camera->GetClippingRange(), 2);
    }
}

void VtkViewWidget::setRangeFrame(RangeFrame&& frame, const std::uint64_t conversionRevision)
{
    setRangeFrame(static_cast<const RangeFrame&>(frame), conversionRevision);
}

void VtkViewWidget::setPointCloud(
    const PointCloudData& cloud, const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        qWarning("VtkViewWidget::setPointCloud received an invalid PointCloudData.");
        return;
    }

    setPointCloud(PointCloudData(cloud), conversionRevision);
}

void VtkViewWidget::setPointCloud(
    PointCloudData&& cloud, const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        qWarning("VtkViewWidget::setPointCloud received an invalid PointCloudData.");
        return;
    }

    m_pointCloudSource.reset();
    m_pointCloudRowStarts.clear();
    m_readoutUnits = {cloud.coordinateUnit, cloud.coordinateUnit};
    applyPointCloudData(std::move(cloud), conversionRevision);
}

void VtkViewWidget::setPointCloud(PointCloudData&& cloud,
                                  std::shared_ptr<const RangeFrame> source,
                                  std::vector<std::size_t> rowPointStarts,
                                  const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        qWarning("VtkViewWidget::setPointCloud received an invalid PointCloudData.");
        return;
    }

    // Keep the grid identity only when the row table describes this exact cloud.
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool consistent = source != nullptr
        && GraphicsRangeGeometry::detail::hasPointRowStarts(*source, rowPointStarts, pointCount);
    m_readoutUnits = source ? rangeReadoutUnits(source.get())
                            : ReadoutUnits{cloud.coordinateUnit, cloud.coordinateUnit};
    m_pointCloudSource = consistent ? std::move(source) : nullptr;
    m_pointCloudRowStarts = consistent ? std::move(rowPointStarts) : std::vector<std::size_t>{};
    applyPointCloudData(std::move(cloud), conversionRevision);
}

void VtkViewWidget::setSurfaceMesh(
    const SurfaceMeshData& mesh, const std::uint64_t conversionRevision)
{
    if (!mesh.isValid())
    {
        qWarning("VtkViewWidget::setSurfaceMesh received an invalid SurfaceMeshData.");
        return;
    }

    setSurfaceMesh(SurfaceMeshData(mesh), conversionRevision);
}

void VtkViewWidget::setSurfaceMesh(
    SurfaceMeshData&& mesh, const std::uint64_t conversionRevision)
{
    if (!mesh.isValid())
    {
        qWarning("VtkViewWidget::setSurfaceMesh received an invalid SurfaceMeshData.");
        return;
    }

    const bool shouldResetCamera = !hasRenderableContent();
    if (m_pointCloudPath.hasData() || m_activeActorKind == ActiveActorKind::PointCloud)
    {
        m_pointCloudPath.clear();
    }
    m_readoutUnits = {mesh.coordinateUnit, mesh.coordinateUnit};
    m_surfacePath.setSurfaceMesh(std::move(mesh));
    updatePickMarkerFromActiveData();
    applyActiveActor();
    finishGeometryUpdate(shouldResetCamera, conversionRevision);
}

void VtkViewWidget::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    if (!graphicsSurfaceAppearanceIsValid(options) || m_surfacePath.renderOptions() == options) return;
    m_surfacePath.setRenderOptions(options);
    scheduleRender();
    flushTargetObservations();
}

const SurfaceRenderOptions& VtkViewWidget::surfaceRenderOptions() const noexcept
{
    return m_surfacePath.renderOptions();
}

void VtkViewWidget::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    if (!graphicsPointCloudAppearanceIsValid(options) || m_pointCloudPath.renderOptions() == options) return;
    m_pointCloudPath.setRenderOptions(options);
    scheduleRender();
}

const PointCloudRenderOptions& VtkViewWidget::pointCloudRenderOptions() const noexcept
{
    return m_pointCloudPath.renderOptions();
}

void VtkViewWidget::applyPointCloudData(
    PointCloudData&& cloud, const std::uint64_t conversionRevision)
{
    const bool shouldResetCamera = !hasRenderableContent();
    rebuildPointCloudPipeline(std::move(cloud));
    applyActiveActor();
    finishGeometryUpdate(shouldResetCamera, conversionRevision);
}

vtkPolyData* VtkViewWidget::currentPolyData() const noexcept
{
    return activePolyData();
}

QImage VtkViewWidget::captureImage() const
{
    return m_vtkWidget == nullptr ? QImage{} : m_vtkWidget->grabFramebuffer();
}

std::optional<GraphicsCameraState> VtkViewWidget::cameraState() const
{
    if (!hasRenderableContent()) return {};
    GraphicsCameraState state;
    auto* camera = m_renderer->GetActiveCamera();
    camera->GetPosition(state.position.data());
    camera->GetFocalPoint(state.focalPoint.data());
    camera->GetViewUp(state.viewUp.data());
    camera->GetClippingRange(state.clippingRange.data());
    camera->GetWindowCenter(state.windowCenter.data());
    camera->GetViewShear(state.viewShear.data());
    state.viewAngle = camera->GetViewAngle(); state.parallelScale = camera->GetParallelScale();
    state.parallelProjection = camera->GetParallelProjection();
    state.useHorizontalViewAngle = camera->GetUseHorizontalViewAngle();
    return state;
}

bool VtkViewWidget::setCameraState(const GraphicsCameraState& state)
{
    if (!hasRenderableContent() || !graphicsCameraStateIsValid(state)) return false;
    auto* camera = m_renderer->GetActiveCamera();
    camera->SetPosition(state.position.data()); camera->SetFocalPoint(state.focalPoint.data()); camera->SetViewUp(state.viewUp.data());
    camera->SetClippingRange(state.clippingRange.data()); camera->SetWindowCenter(state.windowCenter[0], state.windowCenter[1]);
    camera->SetViewShear(state.viewShear[0], state.viewShear[1], state.viewShear[2]); camera->SetViewAngle(state.viewAngle); camera->SetParallelScale(state.parallelScale);
    camera->SetParallelProjection(state.parallelProjection); camera->SetUseHorizontalViewAngle(state.useHorizontalViewAngle);
    scheduleRender();
    return true;
}

void VtkViewWidget::resetCamera()
{
    if (!hasRenderableContent())
    {
        return;
    }

    if (!m_initialCamera.valid)
    {
        establishInitialCamera();
        return;
    }

    // ResetCamera() only fits the scene using the current camera direction. It
    // therefore preserves a user's tilt/rotation instead of returning to the
    // initial view captured when the data was first presented.
    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->SetPosition(m_initialCamera.position.data());
    camera->SetFocalPoint(m_initialCamera.focalPoint.data());
    camera->SetViewUp(m_initialCamera.viewUp.data());
    camera->SetWindowCenter(m_initialCamera.windowCenter[0], m_initialCamera.windowCenter[1]);
    camera->SetViewShear(m_initialCamera.viewShear.data());
    camera->SetViewAngle(m_initialCamera.viewAngle);
    camera->SetParallelScale(m_initialCamera.parallelScale);
    camera->SetParallelProjection(m_initialCamera.parallelProjection);
    camera->SetUseHorizontalViewAngle(m_initialCamera.useHorizontalViewAngle);
    // Restore orientation, then fit the current bounds instead of the first frame's extent.
    m_renderer->ResetCamera();
    if (!m_preserveCameraOnHintChange) applyInitialViewHint();
    else camera->Dolly(1.0 / m_initialDistanceScale);
    m_renderer->ResetCameraClippingRange();
    scheduleRender();
}

void VtkViewWidget::rotateCamera(const double azimuthDegrees, const double elevationDegrees)
{
    const auto state = cameraState();
    if (!state || !graphicsCameraRotationIsValid(azimuthDegrees, elevationDegrees) || !graphicsCameraDollyIsValid(*state, 1))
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
    const auto state = cameraState();
    if (!state || !graphicsCameraDollyIsValid(*state, factor))
    {
        return;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    if (camera->GetParallelProjection()) camera->SetParallelScale(camera->GetParallelScale() / factor);
    else camera->Dolly(factor);
    m_renderer->ResetCameraClippingRange();
    scheduleRender();
}

void VtkViewWidget::setInitialViewHint(std::optional<InitialView3D> view)
{
    if (m_initialViewHint == view)
    {
        return;
    }

    m_initialViewHint = std::move(view);
    if (!m_preserveCameraOnHintChange || !hasRenderableContent()) m_initialCamera = {};
}

void VtkViewWidget::setPreserveCameraOnHintChange(bool preserve) noexcept
{
    m_preserveCameraOnHintChange = preserve;
}

InitialView3D VtkViewWidget::currentCameraView() const
{
    InitialView3D view;
    vtkCamera* camera = m_renderer->GetActiveCamera();
    double position[3], focal[3];
    camera->GetPosition(position);
    camera->GetFocalPoint(focal);
    camera->GetViewUp(view.viewUp.data());
    for (std::size_t i = 0; i < 3; ++i) view.lookDirection[i] = focal[i] - position[i];
    return view;
}

std::optional<InitialView3D> VtkViewWidget::establishedView() const
{
    if (!m_initialCamera.valid || !hasRenderableContent()) return std::nullopt;
    InitialView3D view;
    for (std::size_t i = 0; i < 3; ++i)
        view.lookDirection[i] = m_initialCamera.focalPoint[i] - m_initialCamera.position[i];
    view.viewUp = m_initialCamera.viewUp;
    return view;
}

void VtkViewWidget::setScreenProjection(const GraphicsScreenProjection::Transform& transform)
{
    // A change of source or mode re-applies the same projection routinely; only
    // an actual change may touch the pipeline.
    const int* size = m_renderWindow->GetSize();
    const bool unchanged = m_screenProjectionInitialized
        && m_screenProjection.rotationDegrees == transform.rotationDegrees
        && m_screenProjection.reflected == transform.reflected
        && m_screenProjectionSize[0] == size[0] && m_screenProjectionSize[1] == size[1];
    if (unchanged)
    {
        return;
    }
    m_screenProjection = transform;
    m_screenProjectionInitialized = true;
    applyScreenProjectionMatrix();
    if (m_interactorStyle != nullptr)
    {
        m_interactorStyle->setScreenProjection(transform);
    }
    m_surfacePath.setScreenReflected(transform.reflected);
    // The user transform changes the projection only. Camera position, focal
    // point, view-up, and zoom are untouched, so the user's view survives a
    // Surface/PointCloud switch and Reset still returns to the same orientation.
    scheduleRender();
}

void VtkViewWidget::applyScreenProjectionMatrix()
{
    auto* camera = m_renderer->GetActiveCamera();
    const int* size = m_renderWindow->GetSize();
    if (m_screenProjection.isIdentity() || size[0] <= 0 || size[1] <= 0)
    {
        m_screenProjectionSize = {size[0], size[1]};
        camera->SetUserTransform(nullptr);
        return;
    }

    // The matrix depends on the viewport aspect, so it is rebuilt whenever the
    // window size changes; a stale matrix would shear the image.
    m_screenProjectionSize = {size[0], size[1]};
    vtkNew<vtkMatrix4x4> matrix;
    const auto values = GraphicsScreenProjection::normalizedDeviceMatrix(m_screenProjection, size[0], size[1]);
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column)
            matrix->SetElement(row, column, values[static_cast<std::size_t>(row * 4 + column)]);
    vtkNew<vtkTransform> projection;
    projection->SetMatrix(matrix);
    camera->SetUserTransform(projection);
}

void VtkViewWidget::refreshScreenProjectionForViewport()
{
    // The first payload can arrive before the window has a size, and a resize can
    // change the aspect without a transform change. Rebuild whenever the size the
    // matrix was built for no longer matches, so the projection is never applied
    // for a stale aspect or skipped because the size was still zero.
    const int* size = m_renderWindow->GetSize();
    if (size[0] == m_screenProjectionSize[0] && size[1] == m_screenProjectionSize[1]) return;
    applyScreenProjectionMatrix();
}

const GraphicsScreenProjection::Transform& VtkViewWidget::screenProjection() const noexcept
{
    return m_screenProjection;
}

void VtkViewWidget::finishGeometryUpdate(
    const bool firstContent, const std::uint64_t conversionRevision)
{
    m_contributionTracker.installRevision(conversionRevision, m_paintCounters.get());
    m_paintRevision.noteContentChanged();
    if (firstContent)
    {
        establishInitialCamera();
    }
    else
    {
        // The camera is kept across live frames, but the geometry may have
        // moved (for example a drifting Z stream); refit near/far at the next
        // render so it is not clipped.
        m_clippingRefitPending = true;
    }
    scheduleRender();
}

void VtkViewWidget::establishInitialCamera()
{
    m_renderer->ResetCamera();
    const double fittedDistance = m_renderer->GetActiveCamera()->GetDistance();
    applyInitialViewHint();
    m_initialDistanceScale = fittedDistance > 0.0
        ? m_renderer->GetActiveCamera()->GetDistance() / fittedDistance : 1.0;
    m_renderer->ResetCameraClippingRange();
    captureInitialCamera();
    scheduleRender();
}

void VtkViewWidget::applyInitialViewHint()
{
    if (!m_initialViewHint.has_value())
    {
        return;
    }

    const std::array<double, 3> lookDirection = normalizedVector(m_initialViewHint->lookDirection);
    const std::array<double, 3> viewUp = normalizedVector(m_initialViewHint->viewUp);
    if (vectorNorm(lookDirection) <= 0.0 || vectorNorm(viewUp) <= 0.0)
    {
        return;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    std::array<double, 3> position{};
    std::array<double, 3> focalPoint{};
    camera->GetPosition(position.data());
    camera->GetFocalPoint(focalPoint.data());

    const std::array<double, 3> currentDirection{
        focalPoint[0] - position[0],
        focalPoint[1] - position[1],
        focalPoint[2] - position[2]
    };
    const double distanceScale = std::max(m_initialViewHint->distanceScale,
                                          std::numeric_limits<double>::epsilon());
    const double focalReach = std::max({std::abs(focalPoint[0]), std::abs(focalPoint[1]), std::abs(focalPoint[2])});
    const double distance = std::max(
        graphicsHintedCameraDistance(vectorNorm(currentDirection), distanceScale, focalReach),
        std::numeric_limits<double>::epsilon());
    const std::array<double, 3> nextPosition{
        focalPoint[0] - lookDirection[0] * distance,
        focalPoint[1] - lookDirection[1] * distance,
        focalPoint[2] - lookDirection[2] * distance
    };

    camera->SetPosition(nextPosition.data());
    camera->SetFocalPoint(focalPoint.data());
    camera->SetViewUp(viewUp.data());
    camera->SetParallelProjection(m_initialViewHint->parallelProjection);
    camera->OrthogonalizeViewUp();
}

void VtkViewWidget::captureInitialCamera()
{
    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->GetPosition(m_initialCamera.position.data());
    camera->GetFocalPoint(m_initialCamera.focalPoint.data());
    camera->GetViewUp(m_initialCamera.viewUp.data());
    camera->GetWindowCenter(m_initialCamera.windowCenter.data());
    camera->GetViewShear(m_initialCamera.viewShear.data());
    m_initialCamera.viewAngle = camera->GetViewAngle();
    m_initialCamera.parallelScale = camera->GetParallelScale();
    m_initialCamera.parallelProjection = camera->GetParallelProjection() != 0;
    m_initialCamera.useHorizontalViewAngle = camera->GetUseHorizontalViewAngle() != 0;
    m_initialCamera.valid = true;
}

void VtkViewWidget::setPointInspectionEnabled(const bool enabled)
{
    if (m_pointInspectionEnabled == enabled)
    {
        return;
    }

    m_pointInspectionEnabled = enabled;
    syncPickList();
    if (!enabled)
    {
        clearPickInfo();
    }
}

void VtkViewWidget::setLengthDisplayUnit(const GraphicsLengthDisplayUnit unit)
{
    if (m_lengthDisplayUnit == unit) return;
    m_lengthDisplayUnit = unit;
    vtkPolyData* data = activePolyData();
    if (!m_hasPickMarker || !m_pickMarkerResolved || m_pickInfoText.isEmpty() || data == nullptr
        || m_pickMarkerPointId < 0 || m_pickMarkerPointId >= data->GetNumberOfPoints()) return;
    const QString detail = pickInfoText(data, m_pickMarkerPointId, m_pickMarkerPosition.data());
    if (detail == m_pickInfoText) return;
    m_pickInfoText = detail;
    emit hoverInfoChanged(detail);
}

VtkViewWidget::ReadoutUnits VtkViewWidget::rangeReadoutUnits(const RangeFrame* source) noexcept
{
    if (source == nullptr) return {};
    return {source->lengthUnit, GraphicsLengthUnit::Millimeter, source->usesPixelGridXY()};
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

    initializePickMarkerDisk(m_pickMarkerOuterData);
    initializePickMarkerDisk(m_pickMarkerHaloData);
    initializePickMarkerDisk(m_pickMarkerCoreData);
    m_pickMarkerOuterMapper->SetInputData(m_pickMarkerOuterData);
    m_pickMarkerHaloMapper->SetInputData(m_pickMarkerHaloData);
    m_pickMarkerCoreMapper->SetInputData(m_pickMarkerCoreData);
    m_pickMarkerOuterActor->SetMapper(m_pickMarkerOuterMapper);
    m_pickMarkerOuterActor->GetProperty()->SetColor(0.0, 0.85, 1.0);
    m_pickMarkerOuterActor->PickableOff();
    m_pickMarkerOuterActor->VisibilityOff();
    m_pickMarkerHaloActor->SetMapper(m_pickMarkerHaloMapper);
    m_pickMarkerHaloActor->GetProperty()->SetColor(1.0, 1.0, 1.0);
    m_pickMarkerHaloActor->PickableOff();
    m_pickMarkerHaloActor->VisibilityOff();
    m_pickMarkerActor->SetMapper(m_pickMarkerCoreMapper);
    m_pickMarkerActor->GetProperty()->SetColor(1.0, 0.0, 0.78);
    m_pickMarkerActor->PickableOff();
    m_pickMarkerActor->VisibilityOff();
    m_pickMarkerRenderer->AddActor(m_pickMarkerOuterActor);
    m_pickMarkerRenderer->AddActor(m_pickMarkerHaloActor);
    m_pickMarkerRenderer->AddActor(m_pickMarkerActor);

    m_renderStartCallback->SetClientData(this);
    m_renderStartCallback->SetCallback([](vtkObject*, unsigned long, void* clientData, void*)
    {
        auto* const widget = static_cast<VtkViewWidget*>(clientData);
        // The projection matrix encodes the viewport aspect. StartEvent is the
        // first point where the size is final for this frame (the window may have
        // had no size when the transform arrived), so refresh it here.
        widget->refreshScreenProjectionForViewport();
        // Refit near/far once per changed geometry, inside the render that
        // needs the prop bounds anyway (also covers Qt paint-driven renders).
        if (widget->m_clippingRefitPending)
        {
            widget->m_clippingRefitPending = false;
            widget->m_renderer->ResetCameraClippingRange();
        }
        widget->updatePickMarkerGeometry();
    });
    m_renderWindow->AddObserver(vtkCommand::StartEvent, m_renderStartCallback);

    connect(trackingWidget, &TrackingVtkWidget::mouseReleased, this, [this](const QPoint& position)
    {
        updatePickInfo(position);
    });
    connect(trackingWidget, &TrackingVtkWidget::resized, this, [this]()
    {
        beginInteractiveResize();
    });
    connect(m_resizeSettledTimer, &QTimer::timeout, this, [this]()
    {
        m_resizeInProgress = false;
        // The projection matrix encodes the viewport aspect, so a settled resize
        // must rebuild it or the image would keep the old shear.
        applyScreenProjectionMatrix();
        scheduleRender();
    });

    // Replace the default trackball style with one that undoes the screen
    // projection for orbit and spin. Pan and dolly already convert real window
    // positions through the composite projection, so they stay untouched.
    if (auto* interactor = trackingWidget->interactor(); interactor != nullptr)
    {
        auto* style = ScreenProjectedInteractorStyle::New();
        style->setScreenProjection(m_screenProjection);
        m_interactorStyle = style;
        interactor->SetInteractorStyle(style);
        style->Delete();
    }

    applyActiveActor();
}

void VtkViewWidget::rebuildPointCloudPipeline(PointCloudData&& cloud)
{
    m_pointCloudPath.setPointCloud(std::move(cloud));
    updatePickMarkerFromActiveData();
}

void VtkViewWidget::applyActiveActor()
{
    ActiveActorKind nextActorKind = ActiveActorKind::None;
    if (m_pointCloudPath.hasData())
    {
        nextActorKind = ActiveActorKind::PointCloud;
    }
    else if (m_surfacePath.hasData())
    {
        nextActorKind = ActiveActorKind::Surface;
    }

    if (nextActorKind == m_activeActorKind)
    {
        return;
    }

    const bool shouldRetainPickMarker = m_hasPickMarker && nextActorKind != ActiveActorKind::None;
    if (!shouldRetainPickMarker)
    {
        clearPickInfo();
    }
    m_renderer->RemoveAllViewProps();
    m_activeActorKind = nextActorKind;
    syncPickList();

    if (nextActorKind == ActiveActorKind::PointCloud)
    {
        m_renderer->AddActor(m_pointCloudPath.actor());
    }
    else if (nextActorKind == ActiveActorKind::Surface)
    {
        m_renderer->AddActor(m_surfacePath.actor());
    }

    // The projection follows the host's view hint; without a hint the view is
    // perspective. A Surface3D <-> PointCloud3D switch must not silently drop
    // an orthographic hint.
    vtkCamera* camera = m_renderer->GetActiveCamera();
    if (!m_preserveCameraOnHintChange || !m_initialCamera.valid)
        camera->SetParallelProjection(m_initialViewHint.has_value() && m_initialViewHint->parallelProjection);
    if (shouldRetainPickMarker && !updatePickMarkerFromActiveData())
    {
        clearPickInfo();
    }
}

vtkPolyData* VtkViewWidget::activePolyData() const noexcept
{
    if (m_activeActorKind == ActiveActorKind::PointCloud && m_pointCloudPath.hasData())
    {
        return m_pointCloudPath.polyData();
    }
    if (m_activeActorKind == ActiveActorKind::Surface && m_surfacePath.hasData())
    {
        return m_surfacePath.polyData();
    }
    // Before the active actor is applied, report the path that has data.
    if (m_pointCloudPath.hasData())
    {
        return m_pointCloudPath.polyData();
    }
    return m_surfacePath.hasData() ? m_surfacePath.polyData() : nullptr;
}

void VtkViewWidget::syncPickList()
{
    m_pointPicker->InitializePickList();
    if (!m_pointInspectionEnabled)
    {
        return;
    }
    if (m_activeActorKind == ActiveActorKind::PointCloud && m_pointCloudPath.hasData())
    {
        m_pointPicker->AddPickList(m_pointCloudPath.actor());
    }
    else if (m_activeActorKind == ActiveActorKind::Surface && m_surfacePath.hasData())
    {
        m_pointPicker->AddPickList(m_surfacePath.actor());
    }
}

void VtkViewWidget::updatePickInfo(const QPoint& widgetPosition)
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
        clearPickInfo();
        return;
    }

    const vtkIdType pointId = m_pointPicker->GetPointId();
    vtkPolyData* activeData = activePolyData();

    if (activeData == nullptr || pointId < 0 || pointId >= activeData->GetNumberOfPoints())
    {
        clearPickInfo();
        return;
    }

    double point[3]{};
    activeData->GetPoint(pointId, point);
    m_pickAnchor = {point[0], point[1], point[2]};
    rememberPickSample(pointId);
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
    m_pickAnchor = {};
    m_pickSampleIndex.reset();
    m_pickGridPosition.reset();
    m_pickMarkerResolved = false;
    setPickMarkerVisibility(false);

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
    if (m_pickMarkerActor == nullptr
        || m_pickMarkerOuterActor == nullptr
        || m_pickMarkerHaloActor == nullptr)
    {
        return;
    }

    m_pickMarkerPointId = pointId;
    m_pickMarkerActorKind = actorKind;
    m_hasPickMarker = true;
    m_pickMarkerResolved = true;
    m_pickMarkerPosition = {point[0], point[1], point[2]};
    updatePickMarkerGeometry();
    scheduleRender(true);
}

void VtkViewWidget::updatePickMarkerGeometry()
{
    if (!m_hasPickMarker
        || !m_pickMarkerResolved
        || m_renderer == nullptr
        || m_pickMarkerOuterData == nullptr
        || m_pickMarkerHaloData == nullptr
        || m_pickMarkerCoreData == nullptr)
    {
        setPickMarkerVisibility(false);
        return;
    }

    m_renderer->SetWorldPoint(m_pickMarkerPosition[0],
                              m_pickMarkerPosition[1],
                              m_pickMarkerPosition[2],
                              1.0);
    m_renderer->WorldToDisplay();
    double displayPoint[3]{};
    m_renderer->GetDisplayPoint(displayPoint);
    if (!std::isfinite(displayPoint[0]) || !std::isfinite(displayPoint[1]))
    {
        setPickMarkerVisibility(false);
        return;
    }

    updatePickMarkerDisk(m_pickMarkerOuterData, displayPoint[0], displayPoint[1], kPickMarkerOuterRadiusPx);
    updatePickMarkerDisk(m_pickMarkerHaloData, displayPoint[0], displayPoint[1], kPickMarkerHaloRadiusPx);
    updatePickMarkerDisk(m_pickMarkerCoreData, displayPoint[0], displayPoint[1], kPickMarkerCoreRadiusPx);
    setPickMarkerVisibility(true);
}

void VtkViewWidget::setPickMarkerVisibility(const bool visible)
{
    if (m_pickMarkerOuterActor != nullptr)
    {
        m_pickMarkerOuterActor->SetVisibility(visible);
    }
    if (m_pickMarkerHaloActor != nullptr)
    {
        m_pickMarkerHaloActor->SetVisibility(visible);
    }
    if (m_pickMarkerActor != nullptr)
    {
        m_pickMarkerActor->SetVisibility(visible);
    }
}

bool VtkViewWidget::updatePickMarkerFromActiveData()
{
    if (!m_hasPickMarker || m_pickMarkerPointId < 0 || m_activeActorKind == ActiveActorKind::None)
    {
        return false;
    }

    vtkPolyData* activeData = activePolyData();

    if (activeData == nullptr)
    {
        return false;
    }

    // Organized data: follow the picked grid sample, so the marker stays on
    // the same row/column while its measured Z changes.
    const QSize gridSize = organizedGridSize();
    if (m_pickGridPosition.has_value() && !gridSize.isEmpty())
    {
        const QPoint position = *m_pickGridPosition;
        if (position.x() >= gridSize.width() || position.y() >= gridSize.height())
        {
            markPickSampleUnavailable();
            return true;
        }
        m_pickSampleIndex = static_cast<std::size_t>(position.y())
            * static_cast<std::size_t>(gridSize.width()) + static_cast<std::size_t>(position.x());
        const vtkIdType pointId = organizedPointId(*m_pickSampleIndex);
        if (pointId < 0 || pointId >= activeData->GetNumberOfPoints())
        {
            markPickSampleUnavailable();
            return true;
        }

        double point[3]{};
        activeData->GetPoint(pointId, point);
        setPickMarker(pointId, m_activeActorKind, point);
        const QString detail = pickInfoText(activeData, pointId, point);
        if (m_pickInfoText != detail)
        {
            m_pickInfoText = detail;
            emit hoverInfoChanged(detail);
        }
        return true;
    }

    // Unorganized data: search around the original pick. Searching around the
    // previous result would let the marker walk along a moving surface.
    const NearestPointResult nearest = findNearestPoint(activeData, m_pickAnchor);
    if (nearest.pointId < 0)
    {
        return false;
    }

    setPickMarker(nearest.pointId, m_activeActorKind, nearest.point);
    rememberPickSample(nearest.pointId);

    const QString detail = pickInfoText(activeData, nearest.pointId, nearest.point);
    if (m_pickInfoText == detail)
    {
        return true;
    }

    m_pickInfoText = detail;
    emit hoverInfoChanged(detail);
    return true;
}

void VtkViewWidget::markPickSampleUnavailable()
{
    const bool wasResolved = m_pickMarkerResolved;
    m_pickMarkerResolved = false;
    setPickMarkerVisibility(false);
    const QString detail = tr("Picked sample has no valid point");
    if (m_pickInfoText != detail)
    {
        m_pickInfoText = detail;
        emit hoverInfoChanged(detail);
    }
    if (wasResolved)
    {
        scheduleRender(true);
    }
}

QSize VtkViewWidget::organizedGridSize() const noexcept
{
    if (m_activeActorKind == ActiveActorKind::Surface)
    {
        const auto size = m_surfacePath.rangeGridSize();
        return QSize(size[0], size[1]);
    }
    if (m_activeActorKind == ActiveActorKind::PointCloud && m_pointCloudSource != nullptr)
    {
        return QSize(m_pointCloudSource->width, m_pointCloudSource->height);
    }
    return {};
}

void VtkViewWidget::rememberPickSample(const vtkIdType pointId)
{
    m_pickSampleIndex = organizedSampleIndex(pointId);
    m_pickGridPosition.reset();
    const QSize size = organizedGridSize();
    if (m_pickSampleIndex.has_value() && !size.isEmpty())
    {
        const auto width = static_cast<std::size_t>(size.width());
        m_pickGridPosition = QPoint(static_cast<int>(*m_pickSampleIndex % width),
                                    static_cast<int>(*m_pickSampleIndex / width));
    }
}

std::optional<std::size_t> VtkViewWidget::organizedSampleIndex(const vtkIdType pointId) const
{
    if (pointId < 0)
    {
        return std::nullopt;
    }
    if (m_activeActorKind == ActiveActorKind::Surface)
    {
        return m_surfacePath.rangeSampleIndex(pointId);
    }
    if (m_activeActorKind != ActiveActorKind::PointCloud || m_pointCloudSource == nullptr)
    {
        return std::nullopt;
    }

    return GraphicsRangeGeometry::detail::sourceSampleForPoint(
        *m_pointCloudSource, m_pointCloudRowStarts, static_cast<std::size_t>(pointId));
}

vtkIdType VtkViewWidget::organizedPointId(const std::size_t sampleIndex) const
{
    if (m_activeActorKind == ActiveActorKind::Surface)
    {
        return m_surfacePath.rangePointId(sampleIndex);
    }
    if (m_activeActorKind != ActiveActorKind::PointCloud || m_pointCloudSource == nullptr)
    {
        return -1;
    }

    const auto pointId = GraphicsRangeGeometry::detail::pointForSourceSample(
        *m_pointCloudSource, m_pointCloudRowStarts, sampleIndex);
    return pointId.has_value() ? static_cast<vtkIdType>(*pointId) : -1;
}

QString VtkViewWidget::pickInfoText(vtkPolyData* activeData, const vtkIdType pointId, const double point[3]) const
{
    if (m_surfacePath.isScalarImageSurface()) {
        return tr("Pixel [%1, %2]  Value %3")
            .arg(point[0], 0, 'f', 0).arg(point[1], 0, 'f', 0).arg(point[2], 0, 'g', 17);
    }
    const auto unit = resolveGraphicsLengthUnit(m_lengthDisplayUnit, m_readoutUnits.source);
    const auto length = [&](const double value) {
        return graphics::lengthReadoutNumber(
            convertGraphicsLength(value, m_readoutUnits.geometry, GraphicsLengthUnit::Millimeter), unit);
    };
    const auto gridNumber = [&](const double value) {
        return m_readoutUnits.pixelGridXY
            ? graphics::lengthReadoutNumber(value, GraphicsLengthUnit::Unspecified) : length(value);
    };
    QString detail = tr("Point %1  X %2  Y %3")
        .arg(pointId)
        .arg(gridNumber(point[0]), gridNumber(point[1]));
    if (m_readoutUnits.pixelGridXY) detail += tr(" (px)");
    detail += tr("  Z %1").arg(length(point[2]));
    if (unit != GraphicsLengthUnit::Unspecified)
        detail += QLatin1Char(' ') + QString::fromUtf8(graphicsLengthUnitSymbol(unit));

    if (activeData == nullptr || activeData->GetPointData() == nullptr)
    {
        return detail;
    }

    if (vtkDataArray* scalars = activeData->GetPointData()->GetScalars();
        scalars != nullptr && scalars->GetNumberOfComponents() == 1)
    {
        const double scalar = scalars->GetTuple1(pointId);
        // The height scalar is Z itself, in the unit shown for Z.
        const bool height = scalars->GetName() && std::strcmp(scalars->GetName(), "Height") == 0;
        detail += tr("  S %1").arg(height ? length(scalar)
                                           : QString::number(scalar, 'f', 3));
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
    // Coalescing keeps the strongest request: an allow-empty request made
    // while a render is already queued must not be lost.
    m_pendingRenderAllowEmpty = m_pendingRenderAllowEmpty || allowEmpty;
    if (m_renderQueued || m_renderWindow == nullptr || m_vtkWidget == nullptr)
    {
        return;
    }

    m_renderQueued = true;
    QTimer::singleShot(0, this, [this]()
    {
        m_renderQueued = false;
        // Take the accumulated request before every exit, so no request made
        // during this dispatch (render, signals or waiters) is consumed here.
        const bool allowEmpty = m_pendingRenderAllowEmpty;
        m_pendingRenderAllowEmpty = false;

        if (m_renderWindow == nullptr || m_vtkWidget == nullptr || !m_vtkWidget->isVisible())
        {
            // No render follows while hidden, so observers registered before the
            // hide settle here. The content revision stays pending for the next
            // visible render.
            static_cast<void>(m_contributionTracker.settlePendingObservers(
                graphics::SourceContributionTracker::TargetState::SkippedHidden));
            flushTargetObservations();
            emit renderFinished();
            completeRenderWaiters();
            return;
        }

        if (!allowEmpty && !hasRenderableContent())
        {
            emit renderFinished();
            completeRenderWaiters();
            return;
        }

        QElapsedTimer diagnosticTimer;
        if (m_diagnosticsEnabled) diagnosticTimer.start();
        m_contributionTracker.beginPaintOrRender();
        m_renderWindow->Render();
        const bool drewNewContent = m_paintRevision.consumePendingPaint();
        m_contributionTracker.completeRender(m_paintCounters.get(), drewNewContent);
        if (m_paintCounters)
        {
            m_paintCounters->notePaintCall();
            if (drewNewContent) m_paintCounters->noteRenderedFrame();
        }
        if (diagnosticTimer.isValid()) m_diagnosticRender.add(diagnosticTimer.nsecsElapsed() / 1000);

        auto completed = m_contributionTracker.takeCompleted();
        if (!completed.empty()) PresentationTargetDispatcher::instance().enqueue(std::move(completed));
        QPointer<VtkViewWidget> self(this);
        emit renderFinished();
        if (!self) return;
        completeRenderWaiters();

    });
}

void VtkViewWidget::flushTargetObservations()
{
    auto completed = m_contributionTracker.takeCompleted();
    if (!completed.empty()) PresentationTargetDispatcher::instance().enqueue(std::move(completed));
}

void VtkViewWidget::observeTarget(std::uint64_t revision, graphics::SourceContributionTracker::TargetObserver observer)
{
    if (!observer) return;
    auto node = PresentationTargetDispatcher::instance().makeObserver(revision, std::move(observer));
    m_contributionTracker.observe(std::move(node), !isVisible());
    flushTargetObservations();
}

void VtkViewWidget::cancelTargetObservations()
{
    m_contributionTracker.cancelObservations();
    flushTargetObservations();
}

void VtkViewWidget::whenRendered(std::function<void()> completion)
{
    if (!completion)
    {
        return;
    }
    if (m_renderWindow == nullptr || m_vtkWidget == nullptr || !isVisible())
    {
        completion();
        return;
    }
    m_renderCompletions.push_back(std::move(completion));
    scheduleRender(true);
}

void VtkViewWidget::completeRenderWaiters()
{
    drainPresentationCompletions(m_renderCompletions);
}

void VtkViewWidget::beginInteractiveResize()
{
    m_resizeInProgress = true;
    if (m_resizeSettledTimer != nullptr)
    {
        m_resizeSettledTimer->start();
    }
}

bool VtkViewWidget::hasRenderableContent() const noexcept
{
    return m_pointCloudPath.hasData()
        || m_surfacePath.hasData();
}

#include "VtkViewWidget.moc"

void VtkViewWidget::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const
{
    if (m_pointCloudSource) GraphicsDiagnosticBuffers::addRange(buffers.spans, *m_pointCloudSource, false);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_pointCloudRowStarts, true);
    m_pointCloudPath.appendDiagnosticBuffers(buffers);
    m_surfacePath.appendDiagnosticBuffers(buffers);
}

void VtkViewWidget::setDiagnosticsEnabled(bool enabled)
{
    if (enabled && !m_diagnosticsEnabled) m_diagnosticRender = {};
    m_diagnosticsEnabled = enabled;
}
