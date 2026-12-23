#include "View3DBackend.h"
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

bool installPreparedDraw(ge::rhi::RhiViewerWidget& view,
                         const std::shared_ptr<GraphicsViewerPreparedDrawPayload>& holder,
                         std::uint64_t revision)
{
    return view.installPreparedDrawPayload(
        holder && holder->payload ? std::optional<ge::rhi::DrawPayload>(std::move(*holder->payload))
                                  : std::nullopt,
        revision);
}

#endif
#if !defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
bool hasSurface(VtkViewWidget& view)
{
    auto* geometry = view.currentPolyData();
    return geometry && geometry->GetNumberOfPolys() > 0;
}

bool setPreparedSurface(VtkViewWidget& view, GraphicsViewerPreparedRange& geometry,
                       std::shared_ptr<const RangeFrame> source, std::uint64_t revision)
{
    auto* current = std::get_if<RangeSurfaceGeometry>(&geometry.value);
    Q_ASSERT(current);
    if (!current) return false;
    view.setPreparedRange(std::move(*current), source.get(), revision);
    return true;
}

// Only the RHI renderer consumes worker-packed payloads; the VTK renderer
// binds the prepared geometry itself and never reaches these helpers.
bool installPreparedDraw(VtkViewWidget&, const std::shared_ptr<GraphicsViewerPreparedDrawPayload>&,
                         std::uint64_t)
{
    return false;
}

#endif

GraphicsViewerDrawFailure drawFailure(const std::shared_ptr<GraphicsViewerPreparedDrawPayload>& holder)
{
    return holder ? holder->failure : GraphicsViewerDrawFailure::Failed;
}
}

View3DBackend::View3DBackend(QWidget* parent)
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
        connect(&view, &Widget::hoverInfoChanged, this, &View3DBackend::hoverInfoChanged);
        connect(&view, &Widget::renderFinished, this, &View3DBackend::renderFinished);
    });
    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        withRenderer(m_widget, [&](auto& view) { return view.zoomCamera(1.25); });
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        withRenderer(m_widget, [&](auto& view) { return view.zoomCamera(0.8); });
    });
    connect(m_actionResetView, &QAction::triggered, this, &View3DBackend::resetView);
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

void View3DBackend::setScalarImage(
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

void View3DBackend::setNextRangeInspectionResource(QString resource)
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

void View3DBackend::setPreparedRange(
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

bool View3DBackend::setPreparedRangePayload(
    const std::pair<int, int> extent, std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload,
    const std::uint64_t conversionRevision)
{
    const auto [width, height] = extent;
    if (!width || !height) { clearData(); return false; }
    const auto failure = drawFailure(payload);
    const bool visible = withRenderer(m_widget, [&](auto& view) {
        return installPreparedDraw(view, payload, conversionRevision);
    });
    m_statusIsPointCloud = false;
    m_statusSummary = visible ? tr("%1x%2").arg(width).arg(height) : tr("No 3D frame");
    reportDrawFailure(failure);
    return visible;
}

void View3DBackend::setRangeFrame(
    const RangeFrame& frame, const std::uint64_t conversionRevision)
{
    setRangeFrame(RangeFrame(frame), conversionRevision);
}

void View3DBackend::setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
{
    if (m_widget != nullptr) withRenderer(m_widget, [&](auto& view) { return view.setPaintCounters(std::move(counters)); });
}

void View3DBackend::reserveContributionSlots(const std::size_t slotCount)
{
    if (m_widget != nullptr) withRenderer(m_widget, [&](auto& view) { return view.reserveContributionSlots(slotCount); });
}

std::uint64_t View3DBackend::allocateConversionRevision() noexcept
{
    return m_widget != nullptr ? withRenderer(m_widget, [&](auto& view) { return view.allocateConversionRevision(); }) : 0U;
}

void View3DBackend::submitConversion(const std::uint64_t revision, const std::size_t slotIndex)
{
    if (!m_widget) return;
    m_targetSerial = revision;
    withRenderer(m_widget, [&](auto& view) {
        view.submitConversion(revision, slotIndex);
        view.flushTargetObservations();
    });
}

void View3DBackend::submitConversion(
    const std::uint64_t revision, const std::size_t* slotIndices, const std::size_t count)
{
    if (!m_widget) return;
    m_targetSerial = revision;
    withRenderer(m_widget, [&](auto& view) {
        view.submitConversion(revision, slotIndices, count);
        view.flushTargetObservations();
    });
}

void View3DBackend::discardConversion(
    const std::uint64_t revision,
    const graphics::PresentationPaintCounters::ContributionOutcome outcome)
{
    if (m_widget != nullptr) withRenderer(m_widget, [&](auto& view) { return view.discardConversion(revision, outcome); });
}

void View3DBackend::observeTarget(std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer)
{
    if (m_widget) withRenderer(m_widget, [&](auto& view) { return view.observeTarget(serial, std::move(observer)); });
    else if (observer) observer(graphics::SourceContributionTracker::TargetState::StaleTarget);
}

void View3DBackend::cancelTargetObservations()
{
    if (m_widget) withRenderer(m_widget, [&](auto& view) { return view.cancelTargetObservations(); });
}

void View3DBackend::whenPresented(std::function<void()> completion)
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

void View3DBackend::setRangeFrame(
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

void View3DBackend::setPointCloud(
    const PointCloudData& cloud, const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    setPointCloud(PointCloudData(cloud), conversionRevision);
}

void View3DBackend::setPointCloud(
    PointCloudData&& cloud, const std::uint64_t conversionRevision)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    // Point clouds bypass surface generation and go straight into the 3D point path.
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

void View3DBackend::setPointCloud(PointCloudData&& cloud,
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

void View3DBackend::setPointCloudPayload(
    std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload,
    const std::uint64_t conversionRevision)
{
    const std::size_t pointCount = payload ? payload->pointCount : 0;
    const auto failure = drawFailure(payload);
    withRenderer(m_widget, [&](auto& view) { return installPreparedDraw(view, payload, conversionRevision); });
    if (reportDrawFailure(failure)) return;

    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("%1 pts")
            .arg(pointCount);
        m_statusPointCount = pointCount;
        m_statusIsPointCloud = true;
    }
}

void View3DBackend::setSurfaceMeshPayload(
    std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload, const std::uint64_t conversionRevision)
{
    const std::size_t pointCount = payload ? payload->pointCount : 0;
    const std::size_t triangleCount = payload ? payload->triangleCount : 0;
    const auto failure = drawFailure(payload);
    const bool visible = withRenderer(m_widget, [&](auto& view) {
        return installPreparedDraw(view, payload, conversionRevision);
    });
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = visible ? tr("%1 pts / %2 tris").arg(pointCount).arg(triangleCount) : tr("No 3D frame");
    reportDrawFailure(failure);
}

void View3DBackend::setScalarImagePayload(
    const QSize extent, std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload,
    const std::uint64_t conversionRevision)
{
    const auto failure = drawFailure(payload);
    const bool visible = withRenderer(m_widget, [&](auto& view) {
        return installPreparedDraw(view, payload, conversionRevision);
    });
    m_statusIsPointCloud = false;
    m_statusSummary = visible
        ? tr("%1x%2 (X/Y pixels, Z value)").arg(extent.width()).arg(extent.height())
        : tr("No 3D frame");
    reportDrawFailure(failure);
}

void View3DBackend::setSurfaceMesh(
    const SurfaceMeshData& mesh, const std::uint64_t conversionRevision)
{
    if (!mesh.isValid())
    {
        clearData();
        return;
    }

    setSurfaceMesh(SurfaceMeshData(mesh), conversionRevision);
}

void View3DBackend::setSurfaceMesh(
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

void View3DBackend::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    withRenderer(m_widget, [&](auto& view) { return view.setSurfaceRenderOptions(options); });
}

const SurfaceRenderOptions& View3DBackend::surfaceRenderOptions() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) -> decltype(auto) { return view.surfaceRenderOptions(); });
}

void View3DBackend::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    withRenderer(m_widget, [&](auto& view) { return view.setPointCloudRenderOptions(options); });
}

const PointCloudRenderOptions& View3DBackend::pointCloudRenderOptions() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) -> decltype(auto) { return view.pointCloudRenderOptions(); });
}

void View3DBackend::setInitialViewHint(std::optional<InitialView3D> view)
{
    withRenderer(m_widget, [&](auto& renderer) { renderer.setInitialViewHint(std::move(view)); });
}

std::optional<InitialView3D> View3DBackend::establishedView() const
{
    return withRenderer(m_widget, [&](auto& view) { return view.establishedView(); });
}

InitialView3D View3DBackend::currentCameraView() const
{
    return withRenderer(m_widget, [&](auto& view) { return view.currentCameraView(); });
}

void View3DBackend::setPreserveCameraOnHintChange(bool preserve) noexcept
{
    withRenderer(m_widget, [&](auto& view) { return view.setPreserveCameraOnHintChange(preserve); });
}

void View3DBackend::setScreenProjection(const GraphicsScreenProjection::Transform& transform)
{
    withRenderer(m_widget, [&](auto& view) { return view.setScreenProjection(transform); });
}

const GraphicsScreenProjection::Transform& View3DBackend::screenProjection() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) -> decltype(auto) { return view.screenProjection(); });
}

void View3DBackend::clearData(const GraphicsViewerDrawFailure reason)
{
    clearData();
    reportDrawFailure(reason);
}

bool View3DBackend::reportDrawFailure(const GraphicsViewerDrawFailure reason)
{
    switch (reason)
    {
    case GraphicsViewerDrawFailure::None:
        return false;
    case GraphicsViewerDrawFailure::TooLarge:
        m_statusSummary = tr("Too many points for the 3D view");
        break;
    case GraphicsViewerDrawFailure::NotEnoughMemory:
        m_statusSummary = tr("Not enough memory for the 3D view");
        break;
    case GraphicsViewerDrawFailure::Failed:
        m_statusSummary = tr("The 3D view could not be built");
        break;
    }
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    qWarning() << "[GraphicsEngine] outcome=not-rendered stage=3d-view reason=" << m_statusSummary;
    return true;
}

void View3DBackend::clearData()
{
    withRenderer(m_widget, [&](auto& view) { return view.clearData(); });
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("No 3D frame");
}

std::optional<GraphicsCameraState> View3DBackend::cameraState() const
{
    return withRenderer(m_widget, [&](auto& view) { return view.cameraState(); });
}

void View3DBackend::adjustCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor)
{
    if (azimuthDegrees != 0 || elevationDegrees != 0) withRenderer(m_widget, [&](auto& view) { return view.rotateCamera(azimuthDegrees, elevationDegrees); });
    if (dollyFactor != 1) withRenderer(m_widget, [&](auto& view) { return view.zoomCamera(dollyFactor); });
}

bool View3DBackend::setCameraState(const GraphicsCameraState& state) { return withRenderer(m_widget, [&](auto& view) { return view.setCameraState(state); }); }

void View3DBackend::resetView()
{
    withRenderer(m_widget, [&](auto& view) { return view.resetCamera(); });
}

bool View3DBackend::setRangeInspectionReferencePlane(std::optional<GraphicsReferencePlane> plane)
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

void View3DBackend::setLengthDisplayUnit(const GraphicsLengthDisplayUnit unit)
{
    withRenderer(m_widget, [&](auto& view) { return view.setLengthDisplayUnit(unit); });
}

void View3DBackend::setPointInspectionEnabled(const bool enabled)
{
    withRenderer(m_widget, [&](auto& view) { return view.setPointInspectionEnabled(enabled); });
}

bool View3DBackend::isPointInspectionEnabled() const noexcept
{
    return withRenderer(m_widget, [&](auto& view) { return view.isPointInspectionEnabled(); });
}

QString View3DBackend::statusSummary() const
{
    return m_statusSummary.isEmpty() ? tr("No 3D frame") : m_statusSummary;
}

QAction* View3DBackend::actionZoomIn() const noexcept
{
    return m_actionZoomIn;
}

QAction* View3DBackend::actionZoomOut() const noexcept
{
    return m_actionZoomOut;
}

QAction* View3DBackend::actionResetView() const noexcept
{
    return m_actionResetView;
}

QAction* View3DBackend::actionRotationSeparator() const noexcept
{
    return m_actionRotationSeparator;
}

QAction* View3DBackend::actionRotateLeft() const noexcept
{
    return m_actionRotateLeft;
}

QAction* View3DBackend::actionRotateRight() const noexcept
{
    return m_actionRotateRight;
}

QAction* View3DBackend::actionRotateUp() const noexcept
{
    return m_actionRotateUp;
}

QAction* View3DBackend::actionRotateDown() const noexcept
{
    return m_actionRotateDown;
}

void View3DBackend::setDiagnosticsEnabled(bool enabled) { withRenderer(m_widget, [&](auto& view) { return view.setDiagnosticsEnabled(enabled); }); }
QJsonObject View3DBackend::diagnosticRenderTiming() const { return withRenderer(m_widget, [&](auto& view) { return view.diagnosticRenderTiming(); }); }
void View3DBackend::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const { withRenderer(m_widget, [&](auto& view) { return view.appendDiagnosticBuffers(buffers); }); }
