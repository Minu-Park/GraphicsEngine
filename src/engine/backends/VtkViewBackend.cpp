#include "VtkViewBackend.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/range/GraphicsViewerPreparedRange.h"

#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
#include "graphics/rhi/RhiViewerWidget.h"
#endif
#if !defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
#include "graphics/vtk/VtkViewWidget.h"
#include <vtkPolyData.h>
#endif
#include "graphics/data/ScreenProjection.h"

#include <QAction>
#include <QIcon>
#include <QVBoxLayout>
#include <QtGlobal>

#include <type_traits>
#include <utility>

namespace
{
QWidget* makeRenderer(QWidget* parent)
{
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
    return new ge::rhi::RhiViewerWidget(parent);
#else
#if defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
    if (configuredGraphicsViewerBackend() == GraphicsViewerBackend::Rhi)
        return new ge::rhi::RhiViewerWidget(parent);
#endif
    return new VtkViewWidget(parent);
#endif
}

template<class Operation>
decltype(auto) withRenderer(QWidget* widget, Operation&& operation)
{
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
    return operation(*static_cast<ge::rhi::RhiViewerWidget*>(widget));
#else
#if defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
    if (configuredGraphicsViewerBackend() == GraphicsViewerBackend::Rhi)
        return operation(*static_cast<ge::rhi::RhiViewerWidget*>(widget));
#endif
    return operation(*static_cast<VtkViewWidget*>(widget));
#endif
}

#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
bool hasSurface(ge::rhi::RhiViewerWidget& view) { return view.hasTriangles(); }

bool setPreparedSurface(ge::rhi::RhiViewerWidget& view, GraphicsViewerPreparedRange& geometry,
                       std::shared_ptr<const RangeFrame> source, std::uint64_t revision)
{
    using Native = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;
    auto* current = std::get_if<Native>(&geometry.value);
    Q_ASSERT(current);
    return current && view.setPreparedRange(*current, std::move(source), revision);
}
#endif
#if !defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
bool hasSurface(VtkViewWidget& view)
{
    auto* geometry = view.currentPolyData();
    return geometry && geometry->GetNumberOfPolys() > 0;
}

bool setPreparedSurface(VtkViewWidget& view, GraphicsViewerPreparedRange& geometry,
                       std::shared_ptr<const RangeFrame>, std::uint64_t revision)
{
    auto* current = std::get_if<RangeSurfaceGeometry>(&geometry.value);
    Q_ASSERT(current);
    if (!current) return false;
    view.setPreparedRange(std::move(*current), revision);
    return true;
}
#endif
}

VtkViewBackend::VtkViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(makeRenderer(this))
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
    withRenderer(m_widget, [this](auto& view) {
        using Widget = std::remove_reference_t<decltype(view)>;
        view.setPointInspectionEnabled(true);
        connect(&view, &Widget::hoverInfoChanged, this, &VtkViewBackend::hoverInfoChanged);
        connect(&view, &Widget::renderFinished, this, &VtkViewBackend::renderFinished);
    });
    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        withRenderer(m_widget, [&](auto& view) { return view.zoomCamera(1.25); });
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        withRenderer(m_widget, [&](auto& view) { return view.zoomCamera(0.8); });
    });
    connect(m_actionResetView, &QAction::triggered, this, &VtkViewBackend::resetView);
    const auto rotateDisplayed = [this](double azimuth, double elevation) {
        const auto delta = GraphicsScreenProjection::displayedDeltaToUntransformed(
            withRenderer(m_widget, [&](auto& view) -> decltype(auto) { return view.screenProjection(); }), azimuth, elevation);
        withRenderer(m_widget, [&](auto& view) { return view.rotateCamera(delta.x, delta.y); });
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
    const bool hasTriangles = withRenderer(m_widget, [&](auto& view) {
        view.setScalarImage(image, conversionRevision);
        return hasSurface(view);
    });
    m_statusIsPointCloud = false;
    m_statusSummary = hasTriangles
        ? tr("%1x%2 (X/Y pixels, Z value)").arg(image.width).arg(image.height)
        : tr("No 3D frame");
}

void VtkViewBackend::setNextRangeInspectionResource(QString resource)
{
    withRenderer(m_widget, [&resource](auto& view) {
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
        if constexpr (std::is_same_v<std::remove_reference_t<decltype(view)>,ge::rhi::RhiViewerWidget>)
            view.setNextRangeInspectionResource(std::move(resource));
        else
#endif
        {
            Q_UNUSED(resource);
            Q_UNUSED(view);
        }
    });
}

void VtkViewBackend::setPreparedRange(
    GraphicsViewerPreparedRange&& geometry, std::shared_ptr<const RangeFrame> source,
    const std::uint64_t conversionRevision)
{
    const auto [width, height] = geometry.extent();
    if (!width || !height) { clearData(); return; }
    const bool visible = withRenderer(m_widget, [&](auto& view) {
        return setPreparedSurface(view, geometry, std::move(source), conversionRevision);
    });
    m_statusIsPointCloud = false;
    m_statusSummary = visible ? tr("%1x%2").arg(width).arg(height) : tr("No 3D frame");
}

void VtkViewBackend::setRangeFrame(
    const RangeFrame& frame, const std::uint64_t conversionRevision)
{
    setRangeFrame(RangeFrame(frame), conversionRevision);
}

void VtkViewBackend::setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
{
    if (m_widget != nullptr) withRenderer(m_widget, [&](auto& view) { return view.setPaintCounters(std::move(counters)); });
}

void VtkViewBackend::reserveContributionSlots(const std::size_t slotCount)
{
    if (m_widget != nullptr) withRenderer(m_widget, [&](auto& view) { return view.reserveContributionSlots(slotCount); });
}

std::uint64_t VtkViewBackend::allocateConversionRevision() noexcept
{
    return m_widget != nullptr ? withRenderer(m_widget, [&](auto& view) { return view.allocateConversionRevision(); }) : 0U;
}

void VtkViewBackend::submitConversion(const std::uint64_t revision, const std::size_t slotIndex)
{
    if (!m_widget) return;
    m_targetSerial = revision;
    withRenderer(m_widget, [&](auto& view) {
        view.submitConversion(revision, slotIndex);
        view.flushTargetObservations();
    });
}

void VtkViewBackend::submitConversion(
    const std::uint64_t revision, const std::size_t* slotIndices, const std::size_t count)
{
    if (!m_widget) return;
    m_targetSerial = revision;
    withRenderer(m_widget, [&](auto& view) {
        view.submitConversion(revision, slotIndices, count);
        view.flushTargetObservations();
    });
}

void VtkViewBackend::discardConversion(
    const std::uint64_t revision,
    const graphics::PresentationPaintCounters::ContributionOutcome outcome)
{
    if (m_widget != nullptr) withRenderer(m_widget, [&](auto& view) { return view.discardConversion(revision, outcome); });
}

void VtkViewBackend::observeTarget(std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer)
{
    if (m_widget) withRenderer(m_widget, [&](auto& view) { return view.observeTarget(serial, std::move(observer)); });
    else if (observer) observer(graphics::SourceContributionTracker::TargetState::StaleTarget);
}

void VtkViewBackend::cancelTargetObservations()
{
    if (m_widget) withRenderer(m_widget, [&](auto& view) { return view.cancelTargetObservations(); });
}

void VtkViewBackend::whenPresented(std::function<void()> completion)
{
    if (m_widget != nullptr)
    {
        withRenderer(m_widget, [&](auto& view) { return view.whenRendered(std::move(completion)); });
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
    withRenderer(m_widget, [&](auto& view) { return view.setRangeFrame(std::move(frame), conversionRevision); });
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
    withRenderer(m_widget, [&](auto& view) { return view.setPointCloud(std::move(cloud), conversionRevision); });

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
    withRenderer(m_widget, [&](auto& view) { return view.setPointCloud(
        std::move(cloud), std::move(source), std::move(rowPointStarts), conversionRevision); });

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
    withRenderer(m_widget, [&](auto& view) { return view.setSurfaceMesh(std::move(mesh), conversionRevision); });
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("%1 pts / %2 tris")
        .arg(pointCount)
        .arg(triangleCount);
}

void VtkViewBackend::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    withRenderer(m_widget, [&](auto& view) { return view.setSurfaceRenderOptions(options); });
}

const SurfaceRenderOptions& VtkViewBackend::surfaceRenderOptions() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) -> decltype(auto) { return view.surfaceRenderOptions(); });
}

void VtkViewBackend::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    withRenderer(m_widget, [&](auto& view) { return view.setPointCloudRenderOptions(options); });
}

const PointCloudRenderOptions& VtkViewBackend::pointCloudRenderOptions() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) -> decltype(auto) { return view.pointCloudRenderOptions(); });
}

void VtkViewBackend::setInitialViewHint(std::optional<InitialView3D> view)
{
    withRenderer(m_widget, [&](auto& renderer) { renderer.setInitialViewHint(std::move(view)); });
}

std::optional<InitialView3D> VtkViewBackend::establishedView() const
{
    return withRenderer(m_widget, [&](auto& view) { return view.establishedView(); });
}

InitialView3D VtkViewBackend::currentCameraView() const
{
    return withRenderer(m_widget, [&](auto& view) { return view.currentCameraView(); });
}

void VtkViewBackend::setPreserveCameraOnHintChange(bool preserve) noexcept
{
    withRenderer(m_widget, [&](auto& view) { return view.setPreserveCameraOnHintChange(preserve); });
}

void VtkViewBackend::setScreenProjection(const GraphicsScreenProjection::Transform& transform)
{
    withRenderer(m_widget, [&](auto& view) { return view.setScreenProjection(transform); });
}

const GraphicsScreenProjection::Transform& VtkViewBackend::screenProjection() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) -> decltype(auto) { return view.screenProjection(); });
}

void VtkViewBackend::clearData()
{
    withRenderer(m_widget, [&](auto& view) { return view.clearData(); });
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("No 3D frame");
}

std::optional<GraphicsCameraState> VtkViewBackend::cameraState() const
{
    return withRenderer(m_widget, [&](auto& view) { return view.cameraState(); });
}

void VtkViewBackend::adjustCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor)
{
    if (azimuthDegrees != 0 || elevationDegrees != 0) withRenderer(m_widget, [&](auto& view) { return view.rotateCamera(azimuthDegrees, elevationDegrees); });
    if (dollyFactor != 1) withRenderer(m_widget, [&](auto& view) { return view.zoomCamera(dollyFactor); });
}

bool VtkViewBackend::setCameraState(const GraphicsCameraState& state) { return withRenderer(m_widget, [&](auto& view) { return view.setCameraState(state); }); }

void VtkViewBackend::resetView()
{
    withRenderer(m_widget, [&](auto& view) { return view.resetCamera(); });
}

bool VtkViewBackend::setRangeInspectionReferencePlane(std::optional<GraphicsReferencePlane> plane)
{
    return withRenderer(m_widget, [&](auto& view) -> bool {
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
        if constexpr (std::is_same_v<std::remove_reference_t<decltype(view)>, ge::rhi::RhiViewerWidget>)
            return view.setRangeInspectionReferencePlane(std::move(plane));
#else
        (void)view;
        (void)plane;
#endif
        return false;
    });
}

void VtkViewBackend::setPointInspectionEnabled(const bool enabled)
{
    withRenderer(m_widget, [&](auto& view) { return view.setPointInspectionEnabled(enabled); });
}

bool VtkViewBackend::isPointInspectionEnabled() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) { return view.isPointInspectionEnabled(); });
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

void VtkViewBackend::setDiagnosticsEnabled(bool enabled) { withRenderer(m_widget, [&](auto& view) { return view.setDiagnosticsEnabled(enabled); }); }
QJsonObject VtkViewBackend::diagnosticRenderTiming() const { return withRenderer(m_widget, [&](auto& view) { return view.diagnosticRenderTiming(); }); }
void VtkViewBackend::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const { withRenderer(m_widget, [&](auto& view) { return view.appendDiagnosticBuffers(buffers); }); }
