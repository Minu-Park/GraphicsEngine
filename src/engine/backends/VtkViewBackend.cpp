#include "VtkViewBackend.h"
#include "engine/GraphicsImageScalar.h"

#include "graphics/vtk/VtkViewWidget.h"
#include "graphics/vtk/ScreenProjection.h"

#include <QAction>
#include <QIcon>
#include <QVBoxLayout>
#include <QtGlobal>
#include <vtkPolyData.h>

#include <utility>

VtkViewBackend::VtkViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new VtkViewWidget(this))
    , m_actionZoomIn(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/zoomIn-48.png")),
                                 tr("Zoom In"),
                                 this))
    , m_actionZoomOut(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/zoomOut-48.png")),
                                  tr("Zoom Out"),
                                  this))
    , m_actionResetView(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/reset-48.png")),
                                    tr("Reset View"),
                                    this))
    , m_actionRotationSeparator(new QAction(this))
    , m_actionRotateLeft(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/back-48.png")),
                                     tr("Rotate Left"),
                                     this))
    , m_actionRotateRight(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/forward-48.png")),
                                      tr("Rotate Right"),
                                      this))
    , m_actionRotateUp(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/collapse-arrow-48.png")),
                                   tr("Rotate Up"),
                                   this))
    , m_actionRotateDown(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/drop-down-arrow-48.png")),
                                     tr("Rotate Down"),
                                     this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    m_actionRotationSeparator->setSeparator(true);
    m_widget->setPointInspectionEnabled(true);
    connect(m_widget, &VtkViewWidget::hoverInfoChanged, this, &VtkViewBackend::hoverInfoChanged);
    connect(m_widget, &VtkViewWidget::renderFinished, this, &VtkViewBackend::renderFinished);
    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        m_widget->zoomCamera(1.25);
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        m_widget->zoomCamera(0.8);
    });
    connect(m_actionResetView, &QAction::triggered, this, &VtkViewBackend::resetView);
    const auto rotateDisplayed = [this](double azimuth, double elevation) {
        const auto delta = GraphicsScreenProjection::displayedDeltaToUntransformed(
            m_widget->screenProjection(), azimuth, elevation);
        m_widget->rotateCamera(delta.x, delta.y);
    };
    connect(m_actionRotateLeft, &QAction::triggered, this, [rotateDisplayed]()
    {
        rotateDisplayed(15.0, 0.0);
    });
    connect(m_actionRotateRight, &QAction::triggered, this, [rotateDisplayed]()
    {
        rotateDisplayed(-15.0, 0.0);
    });
    connect(m_actionRotateUp, &QAction::triggered, this, [rotateDisplayed]()
    {
        rotateDisplayed(0.0, -15.0);
    });
    connect(m_actionRotateDown, &QAction::triggered, this, [rotateDisplayed]()
    {
        rotateDisplayed(0.0, 15.0);
    });
}

void VtkViewBackend::setScalarImage(
    const GraphicsImage& image, const std::uint64_t conversionRevision)
{
    if (!graphicsImageCanFormSurface(image)) { clearData(); return; }
    m_widget->setScalarImage(image, conversionRevision);
    m_statusIsPointCloud = false;
    auto* geometry = m_widget->currentPolyData();
    m_statusSummary = geometry != nullptr && geometry->GetNumberOfPolys() > 0
        ? tr("%1x%2 (X/Y pixels, Z value)").arg(image.width).arg(image.height)
        : tr("No 3D frame");
}

void VtkViewBackend::setPreparedRange(
    RangeSurfaceGeometry&& geometry, const std::uint64_t conversionRevision)
{
    if (!geometry.topology) { clearData(); return; }
    const auto width = geometry.topology->width, height = geometry.topology->height;
    m_widget->setPreparedRange(std::move(geometry), conversionRevision);
    m_statusIsPointCloud = false;
    m_statusSummary = tr("%1x%2").arg(width).arg(height);
}

void VtkViewBackend::setRangeFrame(
    const RangeFrame& frame, const std::uint64_t conversionRevision)
{
    setRangeFrame(RangeFrame(frame), conversionRevision);
}

void VtkViewBackend::setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
{
    if (m_widget != nullptr) m_widget->setPaintCounters(std::move(counters));
}

void VtkViewBackend::reserveContributionSlots(const std::size_t slotCount)
{
    if (m_widget != nullptr) m_widget->reserveContributionSlots(slotCount);
}

std::uint64_t VtkViewBackend::allocateConversionRevision() noexcept
{
    return m_widget != nullptr ? m_widget->allocateConversionRevision() : 0U;
}

void VtkViewBackend::submitConversion(const std::uint64_t revision, const std::size_t slotIndex)
{
    if (m_widget != nullptr) { m_targetSerial = revision; m_widget->submitConversion(revision, slotIndex); m_widget->flushTargetObservations(); }
}

void VtkViewBackend::submitConversion(
    const std::uint64_t revision, const std::size_t* slotIndices, const std::size_t count)
{
    if (m_widget != nullptr) { m_targetSerial = revision; m_widget->submitConversion(revision, slotIndices, count); m_widget->flushTargetObservations(); }
}

void VtkViewBackend::discardConversion(
    const std::uint64_t revision,
    const graphics::PresentationPaintCounters::ContributionOutcome outcome)
{
    if (m_widget != nullptr) m_widget->discardConversion(revision, outcome);
}

void VtkViewBackend::observeTarget(std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer)
{
    if (m_widget) m_widget->observeTarget(serial, std::move(observer));
    else if (observer) observer(graphics::SourceContributionTracker::TargetState::StaleTarget);
}

void VtkViewBackend::cancelTargetObservations()
{
    if (m_widget) m_widget->cancelTargetObservations();
}

void VtkViewBackend::whenPresented(std::function<void()> completion)
{
    if (m_widget != nullptr)
    {
        m_widget->whenRendered(std::move(completion));
    }
    else if (completion)
    {
        completion();
    }
}

void VtkViewBackend::setRangeFrame(
    RangeFrame&& frame, const std::uint64_t conversionRevision)
{
    if (!frame.isValid())
    {
        clearData();
        return;
    }

    const int width = frame.width;
    const int height = frame.height;
    m_widget->setRangeFrame(std::move(frame), conversionRevision);
    m_statusIsPointCloud = false;
    m_statusSummary = tr("%1x%2")
        .arg(width)
        .arg(height);
}

void VtkViewBackend::setPointCloud(
    const PointCloudData& cloud, const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    setPointCloud(PointCloudData(cloud), conversionRevision);
}

void VtkViewBackend::setPointCloud(
    PointCloudData&& cloud, const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    // Point clouds bypass surface generation and go straight into the VTK point path.
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    m_widget->setPointCloud(std::move(cloud), conversionRevision);

    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("%1 pts")
            .arg(pointCount);
        m_statusPointCount = pointCount;
        m_statusIsPointCloud = true;
    }
}

void VtkViewBackend::setPointCloud(PointCloudData&& cloud,
                                   std::shared_ptr<const RangeFrame> source,
                                   std::vector<std::size_t> rowPointStarts,
                                   const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    const std::size_t pointCount = cloud.xyz.size() / 3U;
    m_widget->setPointCloud(
        std::move(cloud), std::move(source), std::move(rowPointStarts), conversionRevision);

    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("%1 pts")
            .arg(pointCount);
        m_statusPointCount = pointCount;
        m_statusIsPointCloud = true;
    }
}

void VtkViewBackend::setSurfaceMesh(
    const SurfaceMeshData& mesh, const std::uint64_t conversionRevision)
{
    if (!mesh.isValid())
    {
        clearData();
        return;
    }

    setSurfaceMesh(SurfaceMeshData(mesh), conversionRevision);
}

void VtkViewBackend::setSurfaceMesh(
    SurfaceMeshData&& mesh, const std::uint64_t conversionRevision)
{
    if (!mesh.isValid())
    {
        clearData();
        return;
    }

    const std::size_t pointCount = mesh.xyz.size() / 3U;
    const std::size_t triangleCount = mesh.triangles.size() / 3U;
    m_widget->setSurfaceMesh(std::move(mesh), conversionRevision);
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("%1 pts / %2 tris")
        .arg(pointCount)
        .arg(triangleCount);
}

void VtkViewBackend::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    m_widget->setSurfaceRenderOptions(options);
}

const SurfaceRenderOptions& VtkViewBackend::surfaceRenderOptions() const noexcept
{
    return m_widget->surfaceRenderOptions();
}

void VtkViewBackend::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    m_widget->setPointCloudRenderOptions(options);
}

const PointCloudRenderOptions& VtkViewBackend::pointCloudRenderOptions() const noexcept
{
    return m_widget->pointCloudRenderOptions();
}

void VtkViewBackend::setInitialViewHint(std::optional<InitialView3D> view)
{
    m_widget->setInitialViewHint(std::move(view));
}

std::optional<InitialView3D> VtkViewBackend::establishedView() const
{
    return m_widget->establishedView();
}

InitialView3D VtkViewBackend::currentCameraView() const
{
    return m_widget->currentCameraView();
}

void VtkViewBackend::setPreserveCameraOnHintChange(bool preserve) noexcept
{
    m_widget->setPreserveCameraOnHintChange(preserve);
}

void VtkViewBackend::setScreenProjection(const GraphicsScreenProjection::Transform& transform)
{
    m_widget->setScreenProjection(transform);
}

const GraphicsScreenProjection::Transform& VtkViewBackend::screenProjection() const noexcept
{
    return m_widget->screenProjection();
}

void VtkViewBackend::clearData()
{
    m_widget->clearData();
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("No 3D frame");
}

std::optional<GraphicsCameraState> VtkViewBackend::cameraState() const
{
    return m_widget->cameraState();
}

void VtkViewBackend::adjustCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor)
{
    if (azimuthDegrees != 0 || elevationDegrees != 0) m_widget->rotateCamera(azimuthDegrees, elevationDegrees);
    if (dollyFactor != 1) m_widget->zoomCamera(dollyFactor);
}

bool VtkViewBackend::setCameraState(const GraphicsCameraState& state) { return m_widget->setCameraState(state); }

void VtkViewBackend::resetView()
{
    m_widget->resetCamera();
}

void VtkViewBackend::setPointInspectionEnabled(const bool enabled)
{
    m_widget->setPointInspectionEnabled(enabled);
}

bool VtkViewBackend::isPointInspectionEnabled() const noexcept
{
    return m_widget->isPointInspectionEnabled();
}

QString VtkViewBackend::statusSummary() const
{
    return m_statusSummary.isEmpty() ? tr("No 3D frame") : m_statusSummary;
}

QAction* VtkViewBackend::actionZoomIn() const noexcept
{
    return m_actionZoomIn;
}

QAction* VtkViewBackend::actionZoomOut() const noexcept
{
    return m_actionZoomOut;
}

QAction* VtkViewBackend::actionResetView() const noexcept
{
    return m_actionResetView;
}

QAction* VtkViewBackend::actionRotationSeparator() const noexcept
{
    return m_actionRotationSeparator;
}

QAction* VtkViewBackend::actionRotateLeft() const noexcept
{
    return m_actionRotateLeft;
}

QAction* VtkViewBackend::actionRotateRight() const noexcept
{
    return m_actionRotateRight;
}

QAction* VtkViewBackend::actionRotateUp() const noexcept
{
    return m_actionRotateUp;
}

QAction* VtkViewBackend::actionRotateDown() const noexcept
{
    return m_actionRotateDown;
}

void VtkViewBackend::setDiagnosticsEnabled(bool enabled) { m_widget->setDiagnosticsEnabled(enabled); }
QJsonObject VtkViewBackend::diagnosticRenderTiming() const { return m_widget->diagnosticRenderTiming(); }
void VtkViewBackend::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const { m_widget->appendDiagnosticBuffers(buffers); }
