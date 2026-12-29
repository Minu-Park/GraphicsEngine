#include "RhiViewerWidget.h"

#include "engine/GraphicsDiagnosticBuffers.h"
#include "engine/GraphicsFrameInternals.h"
#include "graphics/LengthReadout.h"
#include "graphics/PresentationCompletion.h"

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QElapsedTimer>
#include <QEvent>
#include <QHideEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTimer>
#include <QWheelEvent>
#include <QWindow>
#include <rhi/qrhi.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace ge::rhi
{
namespace
{
#if defined(Q_OS_MACOS)
constexpr auto requestedApi = QRhiWidget::Api::Metal;
constexpr auto expectedBackend = QRhi::Metal;
#elif defined(Q_OS_WIN)
constexpr auto requestedApi = QRhiWidget::Api::Direct3D11;
constexpr auto expectedBackend = QRhi::D3D11;
#else
constexpr auto requestedApi = QRhiWidget::Api::Vulkan;
constexpr auto expectedBackend = QRhi::Vulkan;
#endif

// A single non-interactive overlay; it never enters the pick list or the
// GPU scene. Logical pixels keep the outline visible on HiDPI displays.
class PickMarker final : public QWidget
{
public:
    static constexpr int halfSize = 7;
    explicit PickMarker(QWidget* parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("GraphicsNativePickMarker"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFixedSize(2 * halfSize, 2 * halfSize);
    }

private:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        const QPointF center(halfSize, halfSize);
        painter.setBrush(QColor(0, 217, 255));
        painter.drawEllipse(center, 6., 6.);
        painter.setBrush(Qt::white);
        painter.drawEllipse(center, 4., 4.);
        painter.setBrush(QColor(255, 0, 199));
        painter.drawEllipse(center, 2.35, 2.35);
    }
};

// Smallest nonzero fitted extent. This is ten times the minimum that
// DrawCore::setCamera accepts for parallelScale and the near plane, so a
// microscopic fit stays accepted without an extent-dependent 1.0 floor. It is
// 0.01 nm: one cell of a 1 nm grid still fills the view.
constexpr double minimumFitExtent = 10 * minimumCameraLength;
// Perspective depth precision needs a bounded far/near ratio; 0.001 is the
// ratio used for depth buffers of 24 bits or more.
constexpr double perspectiveNearFarRatio = .001;

// The view of content without a hint: from above, in parallel projection.
constexpr InitialView3D defaultView{{0,0,-1},{0,1,0},1.0,true};

double vectorLength(const std::array<double,3>& value)
{
    return std::hypot(value[0], value[1], value[2]);
}

bool usableDirection(const std::array<double,3>& value)
{
    // The length envelope matches graphicsCameraStateIsValid, whose limits
    // DrawCore applies before accepting a camera.
    const double length = vectorLength(value);
    return std::isfinite(length) && length >= 1.e-100 && length <= 1.e100;
}

double normalizedCrossLength(const std::array<double,3>& first,
                             const std::array<double,3>& second)
{
    const double firstLength = vectorLength(first), secondLength = vectorLength(second);
    const std::array<double,3> cross{
        first[1] / firstLength * (second[2] / secondLength)
            - first[2] / firstLength * (second[1] / secondLength),
        first[2] / firstLength * (second[0] / secondLength)
            - first[0] / firstLength * (second[2] / secondLength),
        first[0] / firstLength * (second[1] / secondLength)
            - first[1] / firstLength * (second[0] / secondLength)};
    return vectorLength(cross);
}

std::array<double,3> cross(const std::array<double,3>& a, const std::array<double,3>& b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// Rotates a value around an axis of any nonzero length, in double: QQuaternion
// and QVector3D treat the short axes of a nanometre view as zero.
std::array<double,3> rotated(const std::array<double,3>& value, std::array<double,3> axis, double degrees)
{
    const double length = vectorLength(axis);
    if (!(length > 0)) return value;
    double along = 0;
    for (int n = 0; n < 3; ++n) {
        axis[n] /= length;
        along += axis[n] * value[n];
    }
    const double angle = degrees * 0.017453292519943295;
    const double sine = std::sin(angle), cosine = std::cos(angle);
    const auto side = cross(axis, value);
    std::array<double,3> result;
    for (int n = 0; n < 3; ++n)
        result[n] = value[n] * cosine + side[n] * sine + axis[n] * along * (1.0 - cosine);
    return result;
}

// Turns the eye around the focal point.
GraphicsCameraState rotatedCamera(GraphicsCameraState camera, double azimuth, double elevation)
{
    std::array<double,3> delta;
    for (int axis = 0; axis < 3; ++axis) delta[axis] = camera.position[axis] - camera.focalPoint[axis];
    const auto spun = rotated(delta,camera.viewUp,azimuth);
    // Elevation rotates around camera left, not right.
    // Cursor and screen-projection signs stay unchanged.
    const auto left = cross(spun,camera.viewUp);
    const auto moved = rotated(spun,left,elevation);
    for (int axis = 0; axis < 3; ++axis) camera.position[axis] = camera.focalPoint[axis] + moved[axis];
    camera.viewUp = rotated(camera.viewUp,left,elevation);
    return camera;
}

// Parallel projection changes its scale; perspective moves the eye.
GraphicsCameraState dolliedCamera(GraphicsCameraState camera, double factor)
{
    if (factor == 1) return camera;
    if (camera.parallelProjection) camera.parallelScale /= factor;
    else for (int axis = 0; axis < 3; ++axis)
        camera.position[axis] = camera.focalPoint[axis]
            + (camera.position[axis] - camera.focalPoint[axis]) / factor;
    return camera;
}

std::array<double,3> replacementViewUp(const std::array<double,3>& lookDirection)
{
    for (const auto& candidate : std::array<std::array<double,3>,3>{{{0,1,0},{1,0,0},{0,0,1}}})
        if (normalizedCrossLength(lookDirection, candidate) > 1.e-8) return candidate;
    return {0,1,0};
}
}

RhiViewerWidget::RhiViewerWidget(QWidget* parent) : QRhiWidget(parent)
{
    setObjectName(QStringLiteral("GraphicsNativeRhiView"));
    setApi(requestedApi);
    connect(this, &QRhiWidget::frameSubmitted, this, &RhiViewerWidget::finishSubmission);
    connect(this, &QRhiWidget::renderFailed, this, [this] {
        // The encoded frame will never be submitted; settle it from the
        // queued call instead of emitting completion inside the failure.
        abandonEncodedFrame();
        noteRenderFailure();
    });
}

void RhiViewerWidget::setScalarImage(const GraphicsImage& image, const std::uint64_t revision)
{
    const auto identity = ++m_internalRevision;
    present(makeScalarImagePayload(image, identity), revision);
}

bool RhiViewerWidget::setPreparedRange(OrganizedSource::SurfaceTopology topology,
                                     GraphicsRangeHandle source,
                                     const std::uint64_t revision)
{
    auto payload = makeDrawPayload(std::move(topology), std::move(source), ++m_internalRevision);
    auto scope = std::exchange(m_nextRangeInspectionResource, {});
    const bool visible = payload.has_value();
    if (visible) std::get<OrganizedSource>(*payload->source).inspectionResource = std::move(scope);
    present(std::move(payload), revision);
    return visible;
}

bool RhiViewerWidget::installPreparedDrawPayload(std::optional<DrawPayload> payload,
                                                  const std::uint64_t revision)
{
    // The worker packed with a deferred placeholder revision; stamp the real
    // internal revision and the queued inspection resource on this thread,
    // exactly as the synchronous setters above do.
    ++m_internalRevision;
    auto scope = std::exchange(m_nextRangeInspectionResource, {});
    const bool visible = payload.has_value();
    if (visible && payload->source) {
        std::visit([this](auto& source) { source.revision = m_internalRevision; }, *payload->source);
        if (auto* source = std::get_if<OrganizedSource>(&*payload->source))
            source->inspectionResource = std::move(scope);
    }
    present(std::move(payload), revision);
    return visible;
}

void RhiViewerWidget::setRangeFrame(RangeFrame&& frame, const std::uint64_t revision)
{
    GraphicsFrameAssembler assembler(GraphicsFrameContext::local());
    assembler.addRange("range", std::move(frame));
    auto published = std::move(assembler).publish();
    GraphicsRangeHandle source;
    if (published) source = GraphicsRangeHandle(published.value(), published.value().ranges().front());
    auto topology = source ? GraphicsRangeGeometry::detail::prepareRangeSurfaceTopology(source) : nullptr;
    if (topology) setPreparedRange(std::move(topology), std::move(source), revision);
    else present(std::nullopt, revision);
}

void RhiViewerWidget::setPointCloud(PointCloudData&& points, const std::uint64_t revision)
{
    present(makeDrawPayload(points, ++m_internalRevision), revision);
}

void RhiViewerWidget::setInitialViewHint(std::optional<InitialView3D> hint)
{
    if (m_preserveHint && m_established) return;
    m_hint = std::move(hint);
}

void RhiViewerWidget::setPointCloud(PointCloudData&& points, GraphicsRangeHandle source,
                                   std::vector<std::size_t> rows, const std::uint64_t revision)
{
    present(makeDrawPayload(points, {std::move(source),std::move(rows),
            ++m_internalRevision, {}, std::exchange(m_nextRangeInspectionResource, {})}), revision);
}

void RhiViewerWidget::setSurfaceMesh(SurfaceMeshData&& mesh, const std::uint64_t revision)
{
    present(makeDrawPayload(mesh, ++m_internalRevision), revision);
}

RhiViewerWidget::ContentBounds RhiViewerWidget::contentBounds(const DrawPayload& payload)
{
    const auto origin = payload.source ? std::visit([](const auto& source) { return source.renderOrigin; }, *payload.source)
                                       : std::array<double,3>{};
    ContentBounds bounds;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        // Bounds were computed while packing; presenting scans no vertices.
        bounds.center[axis] = origin[axis] + (payload.boundsMinimum[axis] + payload.boundsMaximum[axis]) * .5;
        bounds.halfExtent[axis] = (payload.boundsMaximum[axis] - payload.boundsMinimum[axis]) * .5;
    }
    return bounds;
}

void RhiViewerWidget::present(std::optional<DrawPayload> payload, const std::uint64_t revision)
{
    if (!payload) {
        discardConversion(revision, graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
        clearData();
        return;
    }
    const bool first = m_points == 0;
    m_points = payload->vertices.size();
    m_hasTriangles = !payload->indices.empty();
    m_staged = payload->source ? std::visit([](const auto& source) { return source.revision; }, *payload->source) : 0U;
    const auto bounds = contentBounds(*payload);
    const bool boundsChanged = bounds.center != m_bounds.center || bounds.halfExtent != m_bounds.halfExtent;
    m_bounds = bounds;
    m_core.setPayload(std::move(*payload));
    m_contributions.installRevision(revision, m_counters.get());
    m_installedRevision = revision;
    // Installed content supersedes any earlier failed attempt; its render
    // (and failure, if any) is still to come.
    m_drawFailed = false;
    m_failedRevision = 0;
    m_renderFinishedOwed = true;
    trackTopLevelWindow();
    if (first || !m_camera) resetCamera();
    else if (boundsChanged) {
        // An explicit clip still applies to the geometry it was set on.
        // For new bounds refit depth only, without resetting the user's view.
        const auto camera = withContentClipping(*m_camera, m_bounds);
        if (camera.clippingRange != m_camera->clippingRange) setCameraState(camera);
    }
    update();
    // An already hidden or unexposed target gets no draw and no further
    // window event, so nothing else would finish this content.
    if (!canRenderNow()) queueUnpresentedSettle();
}

void RhiViewerWidget::clearData()
{
    m_core.setPayload({});
    m_points = m_staged = m_installedRevision = 0;
    m_hasTriangles = false;
    m_drag.reset();
    m_rangePick.reset();
    m_pick.reset();
    updatePickMarker();
    m_rangeReference.reset();
    m_planeSelection.reset();
    m_nextRangeInspectionResource.clear();
    m_camera.reset();
    m_established.reset();
    m_hint.reset();
    setScreenProjection({});
    m_contributions.clearPending(m_counters.get(), graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
    flushTargetObservations();
    reportInspection({});
    update();
}

GraphicsCameraState RhiViewerWidget::fittedCamera() const
{
    GraphicsCameraState camera;
    camera.focalPoint = m_bounds.center;
    const double largestHalfExtent = std::max({m_bounds.halfExtent[0], m_bounds.halfExtent[1], m_bounds.halfExtent[2]});
    // Fit the real extent. The former 1.0 half-extent floor left sub-mm
    // content invisible; keep 1.0 only as the no-extent fallback so a
    // single point keeps its previous camera.
    const double extentFloor = largestHalfExtent > 0 ? minimumFitExtent : 1.0;
    const double span = std::max(largestHalfExtent, extentFloor);
    const double aspect = height() > 0 ? std::max(double(width()) / height(), .1) : 1.0;
    const auto hint = m_hint.value_or(defaultView);
    // Replace only an unusable part of the hint; the cross threshold matches
    // the camera validity check in DrawCore. The look length is not a
    // distance: distanceScale owns that.
    std::array<double,3> lookDirection = hint.lookDirection;
    if (!usableDirection(lookDirection)) lookDirection = {0,0,-1};
    const double lookLength = vectorLength(lookDirection);
    for (double& component : lookDirection) component /= lookLength;
    std::array<double,3> viewUp = hint.viewUp;
    if (!usableDirection(viewUp) || normalizedCrossLength(lookDirection, viewUp) <= 1.e-8)
        viewUp = replacementViewUp(lookDirection);
    // A file-view reset keeps the projection already established for this grid,
    // even if the other 3D display mode offers a different resource hint.
    camera.parallelProjection = m_preserveHint && m_established
        ? m_established->parallelProjection : hint.parallelProjection;
    camera.viewUp = viewUp;
    // Fit the bounds along the axes of the displayed picture, which the screen
    // projection turns against the camera. The depth counts too, so that the
    // content keeps its height in the view when an orbit turns it upright.
    const auto basis = GraphicsScreenProjection::cameraBasis(lookDirection, viewUp);
    const double angle = m_projection.rotationDegrees * 0.017453292519943295;
    const double cosine = std::cos(angle), sine = std::sin(angle);
    double across = 0, along = 0, depth = 0;
    for (int axis = 0; axis < 3; ++axis) {
        across += m_bounds.halfExtent[axis] * std::abs(cosine * basis.right[axis] - sine * basis.up[axis]);
        along += m_bounds.halfExtent[axis] * std::abs(sine * basis.right[axis] + cosine * basis.up[axis]);
        depth += m_bounds.halfExtent[axis] * std::abs(lookDirection[axis]);
    }
    camera.parallelScale = 1.25 * std::max({across / aspect, along, depth, extentFloor});
    double fittedDistance = span * 4.0;
    if (!camera.parallelProjection) {
        // Fit the bounding sphere to the narrower field of view. As the
        // viewport narrows, fitting to the vertical angle alone clips X.
        const double vertical = camera.viewAngle * 0.008726646259971648;
        const double halfFov = std::min(vertical, std::atan(std::tan(vertical) * aspect));
        const double radius = std::hypot(m_bounds.halfExtent[0], m_bounds.halfExtent[1], m_bounds.halfExtent[2]);
        fittedDistance = std::max(fittedDistance, 1.1 * radius / std::sin(halfFov));
    }
    // The far plane below adds three spans to the distance.
    const double reach = span * 3.0
        + std::max({std::abs(m_bounds.center[0]), std::abs(m_bounds.center[1]), std::abs(m_bounds.center[2])});
    const double distance = graphicsHintedCameraDistance(
        fittedDistance, std::max(hint.distanceScale, 1.0), reach);
    for (int n = 0; n < 3; ++n) camera.position[n] = m_bounds.center[n] - distance * lookDirection[n];
    camera.clippingRange = {.01, (distance + span * 3.0)};
    return withContentClipping(camera, m_bounds);
}

GraphicsCameraState RhiViewerWidget::withContentClipping(GraphicsCameraState camera,
                                                         const ContentBounds& bounds) const
{
    std::array<double,3> direction{};
    for (int axis = 0; axis < 3; ++axis)
        direction[axis] = camera.focalPoint[axis] - camera.position[axis];
    const double distance = std::hypot(direction[0],direction[1],direction[2]);
    if (!std::isfinite(distance) || distance <= 0) return camera;

    // Project the world AABB onto the unchanged sightline, in double.
    double depth = 0, radius = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const auto forward = direction[axis] / distance;
        depth += (bounds.center[axis] - camera.position[axis]) * forward;
        radius += bounds.halfExtent[axis] * std::abs(forward);
    }

    constexpr double minimumNear = minimumCameraLength, maximumFar = 1.e15;
    const double nearest = depth - radius, farthest = depth + radius;
    // Entirely behind the eye: leave a valid projection that clips it out.
    if (!std::isfinite(nearest) || !std::isfinite(farthest) || farthest <= minimumNear)
        return camera;
    // Relative padding only: an absolute term would dominate the whole
    // depth range of microscopic scenes. The float-epsilon term keeps the
    // planes distinct in Float32 when the content is flat along the view.
    const double padding = std::max(radius * .02,
        std::abs(farthest) * (8.0 * std::numeric_limits<float>::epsilon()));
    const double farPlane = std::min(maximumFar, farthest + padding);
    double nearPlane = std::max(minimumNear, nearest - padding);
    if (!camera.parallelProjection) {
        // Perspective depth resolution collapses when the near plane falls
        // to minimumNear. Bound the ratio instead; a content-derived plane
        // already beyond the bound is unchanged, and the linear parallel
        // depth needs no such bound.
        double nearFloor = farPlane * perspectiveNearFarRatio;
        // An eye outside the bounds must not lose content in front of it.
        // Visible content is no closer than the bounds, so its depth is at
        // least that distance times the cosine of the widest view ray. This
        // also holds when wide bounds extend behind the eye. Half of the
        // depth leaves room for Float32 vertices and a later resize.
        std::array<double,3> outside{};
        for (int axis = 0; axis < 3; ++axis)
            outside[axis] = std::max(0.0,
                std::abs(camera.position[axis] - bounds.center[axis]) - bounds.halfExtent[axis]);
        const double aspect = height() > 0 ? double(width()) / height() : 1.0;
        const double slope = std::tan(camera.viewAngle * 0.008726646259971648);
        const double visibleDepth = std::max(nearest,
            vectorLength(outside) / std::hypot(1.0, slope, slope * aspect));
        if (visibleDepth > minimumNear) nearFloor = std::min(nearFloor, visibleDepth * .5);
        nearPlane = std::max(nearPlane, nearFloor);
    }
    if (farPlane > nearPlane && static_cast<float>(farPlane) > static_cast<float>(nearPlane))
        camera.clippingRange = {nearPlane, farPlane};
    return camera;
}

void RhiViewerWidget::resetCamera()
{
    if (!m_points) return;
    if (setCameraState(fittedCamera())) m_established = currentCameraView();
}

InitialView3D RhiViewerWidget::currentCameraView() const
{
    if (!m_camera) return defaultView;
    const auto& c = *m_camera;
    std::array<double,3> look;
    for (int axis = 0; axis < 3; ++axis) look[axis] = c.focalPoint[axis] - c.position[axis];
    const double distance = vectorLength(look);
    for (double& component : look) component /= distance;
    return {look,c.viewUp,1.0,c.parallelProjection};
}

bool RhiViewerWidget::setCameraState(const GraphicsCameraState& camera)
{
    if (!m_core.setCamera(camera)) return false;
    m_camera = camera;
    // A new attempt is scheduled below, so an earlier failure no longer
    // decides the pending observers.
    m_drawFailed = false;
    m_failedRevision = 0;
    update();
    return true;
}

bool RhiViewerWidget::moveCamera(const CameraGesture& gesture)
{
    if (!m_camera) return false;
    const auto moved = [&](const GraphicsCameraState& camera, const ContentBounds& bounds, bool hasContent) {
        auto result = gesture(camera);
        // Orbit and perspective dolly move the eye relative to the content.
        // Parallel zoom changes only scale, so a caller's depth range still applies.
        // Panning moves the eye and the focal point together and keeps it as well.
        if (result && hasContent && result->position != camera.position && result->focalPoint == camera.focalPoint)
            *result = withContentClipping(*result, bounds);
        return result;
    };
    const auto camera = moved(*m_camera, m_bounds, m_points != 0);
    if (!camera || !setCameraState(*camera)) return false;
    m_core.moveRetainedCameras([&](const GraphicsCameraState& retained, const DrawPayload& payload) {
        return moved(retained, contentBounds(payload), true).value_or(retained);
    });
    return true;
}

bool RhiViewerWidget::adjustCamera(double azimuth, double elevation, double dollyFactor)
{
    if (!graphicsCameraRotationIsValid(azimuth, elevation)) return false;
    return moveCamera([=](GraphicsCameraState camera) -> std::optional<GraphicsCameraState> {
        if (azimuth != 0 || elevation != 0) camera = rotatedCamera(camera, azimuth, elevation);
        if (!graphicsCameraDollyIsValid(camera, dollyFactor)) return std::nullopt;
        return dolliedCamera(camera, dollyFactor);
    });
}

void RhiViewerWidget::rotateCamera(double azimuth, double elevation)
{
    adjustCamera(azimuth, elevation, 1);
}

void RhiViewerWidget::zoomCamera(double factor)
{
    adjustCamera(0, 0, factor);
}

void RhiViewerWidget::setScreenProjection(const GraphicsScreenProjection::Transform& transform)
{
    m_projection = transform;
    m_core.setScreenProjection(transform);
    update();
}

bool RhiViewerWidget::setRangeInspectionReferencePlane(std::optional<GraphicsReferencePlane> plane)
{
    const auto selected = m_rangePick ? m_core.followRangePick(*m_rangePick) : RangePickUpdate{};
    if (plane) {
        if (!selected.sample || selected.sample->pixelGridXY || selected.sample->lengthUnit == GraphicsLengthUnit::Unspecified
            || !plane->signedDistanceMm(selected.sample->position)) return false;
        m_rangeReference = RangeReference{selected.sample->anchor.resource, *plane};
    } else {
        m_rangeReference.reset();
    }
    const bool wasSelecting = m_planeSelection.has_value();
    m_planeSelection.reset();
    if (selected.sample) reportInspection(rangeInspectionText(*selected.sample));
    else if (wasSelecting) reportInspection({});
    return true;
}

void RhiViewerWidget::setPointInspectionEnabled(bool enabled)
{
    m_inspection = enabled;
    if (!enabled) {
        m_rangePick.reset();
        m_pick.reset();
        updatePickMarker();
        m_planeSelection.reset();
        reportInspection({});
    }
}

void RhiViewerWidget::reportInspection(const QString& text)
{
    if (text == m_lastInspection) return;
    m_lastInspection = text;
    emit hoverInfoChanged(text);
}

void RhiViewerWidget::updatePickMarker()
{
    const auto at = m_pick && m_submittedSize == size()
        ? m_core.submittedMarkerPosition(*m_pick, size()) : std::nullopt;
    if (!at) {
        if (m_pickMarker) m_pickMarker->hide();
        return;
    }
    if (!m_pickMarker) m_pickMarker = new PickMarker(this);
    m_pickMarker->move(at->toPoint() - QPoint(PickMarker::halfSize, PickMarker::halfSize));
    m_pickMarker->show();
}

QString RhiViewerWidget::rangeInspectionText(const PickedRangeSample& point) const
{
    const auto unit = resolveGraphicsLengthUnit(m_lengthDisplayUnit, point.lengthUnit);
    const auto symbol = QString::fromUtf8(graphicsLengthUnitSymbol(unit));
    const auto gridUnit = point.pixelGridXY ? GraphicsLengthUnit::Unspecified : unit;
    auto detail = tr("Sample %1  X %2  Y %3").arg(point.sample)
        .arg(graphics::lengthReadoutNumber(point.position[0], gridUnit),
             graphics::lengthReadoutNumber(point.position[1], gridUnit));
    if (point.pixelGridXY) detail += tr(" (px)");
    else if (!symbol.isEmpty()) detail += QStringLiteral(" (%1)").arg(symbol);
    detail += tr("  Z %1").arg(graphics::lengthReadoutNumber(point.position[2], unit));
    if (!symbol.isEmpty()) detail += QLatin1Char(' ') + symbol;
    if (point.depthIsCalibrated) detail += tr("  Raw %1").arg(point.depthSample, 0, 'g', 9);
    if (point.intensity) detail += tr("  Intensity %1").arg(*point.intensity, 0, 'g', 9);
    if (point.confidence) detail += tr("  Confidence %1").arg(*point.confidence, 0, 'g',
        std::numeric_limits<float>::max_digits10);
    if (point.rgb) detail += tr("  RGB [%1, %2, %3]")
        .arg((*point.rgb)[0]).arg((*point.rgb)[1]).arg((*point.rgb)[2]);
    if (m_rangeReference && m_rangeReference->resource == point.anchor.resource
        && !point.pixelGridXY && !symbol.isEmpty()) {
        if (const auto distance = m_rangeReference->plane.signedDistanceMm(point.position)) {
            const QString sign = *distance > 0.0 ? QStringLiteral("+") : QString{};
            const double shown = convertGraphicsLength(*distance, GraphicsLengthUnit::Millimeter, unit);
            detail += tr("  Plane deviation %1 %2").arg(sign + QString::number(shown, 'g', 9), symbol);
        }
    }
    return detail;
}

QString RhiViewerWidget::inspectionText(const InspectionSample& sample) const
{
    if (const auto* scalar = std::get_if<PickedScalarImagePixel>(&sample))
        return tr("Pixel [%1, %2]  Value %3")
            .arg(scalar->pixel.x).arg(scalar->pixel.y).arg(scalar->pixel.value,0,'g',17);
    if (const auto* point = std::get_if<PickedRangeSample>(&sample)) return rangeInspectionText(*point);

    const auto& vertex = std::get<PickedGeometryVertex>(sample);
    const auto unit = resolveGraphicsLengthUnit(m_lengthDisplayUnit, vertex.lengthUnit);
    const auto symbol = QString::fromUtf8(graphicsLengthUnitSymbol(unit));
    auto detail = tr("Point %1  X %2  Y %3  Z %4").arg(vertex.vertex)
        .arg(graphics::lengthReadoutNumber(vertex.position[0], unit),
             graphics::lengthReadoutNumber(vertex.position[1], unit),
             graphics::lengthReadoutNumber(vertex.position[2], unit));
    if (!symbol.isEmpty()) detail += QLatin1Char(' ') + symbol;
    if (vertex.legacyScalar)
        detail += tr("  S %1").arg(*vertex.legacyScalar, 0, 'g', 9);
    if (vertex.scalar) {
        if (vertex.scalarName.isEmpty()) detail += tr("  S %1").arg(*vertex.scalar, 0, 'g', 9);
        else detail += QStringLiteral("  %1 %2").arg(vertex.scalarName, QString::number(*vertex.scalar, 'g', 9));
    }
    if (vertex.rgb) detail += tr("  RGB [%1, %2, %3]")
        .arg((*vertex.rgb)[0]).arg((*vertex.rgb)[1]).arg((*vertex.rgb)[2]);
    return detail;
}

void RhiViewerWidget::setLengthDisplayUnit(const GraphicsLengthDisplayUnit unit)
{
    if (m_lengthDisplayUnit == unit) return;
    m_lengthDisplayUnit = unit;
    // The selected sample stays; only its text changes. A plane selection
    // shows progress instead of a value.
    if (m_pick && !m_planeSelection) reportInspection(inspectionText(*m_pick));
}

void RhiViewerWidget::panCamera(double dx, double dy)
{
    if (height() <= 0) return;
    moveCamera([this, dx, dy](GraphicsCameraState camera) -> std::optional<GraphicsCameraState> {
        std::array<double, 3> look;
        for (int axis = 0; axis < 3; ++axis)
            look[axis] = camera.focalPoint[axis] - camera.position[axis];
        const auto basis = GraphicsScreenProjection::cameraBasis(look, camera.viewUp);
        if (!basis.valid) return std::nullopt;
        const double halfHeight = camera.parallelProjection ? camera.parallelScale
            : std::hypot(look[0], look[1], look[2]) * std::tan(camera.viewAngle * 0.008726646259971648);
        const double perPixel = 2.0 * halfHeight / height();
        for (int axis = 0; axis < 3; ++axis) {
            const double shift = -(basis.right[axis] * dx + basis.up[axis] * dy) * perPixel;
            camera.position[axis] += shift;
            camera.focalPoint[axis] += shift;
        }
        return camera;
    });
}

void RhiViewerWidget::spinCamera(const QPointF& previous, const QPointF& current)
{
    if (!m_camera || width() <= 0 || height() <= 0) return;
    const double centerX = width() * .5, centerY = height() * .5;
    const auto untransformed = [&](const QPointF& point) {
        return GraphicsScreenProjection::displayedDeltaToUntransformed(
            m_projection, point.x() - centerX, -(point.y() - centerY));
    };
    const auto before = untransformed(previous), after = untransformed(current);
    if ((before.x == 0.0 && before.y == 0.0) || (after.x == 0.0 && after.y == 0.0)) return;
    const double fullTurn = 2.0 * 3.14159265358979323846;
    const double angle = std::remainder(std::atan2(after.y, after.x)
                                        - std::atan2(before.y, before.x), fullTurn);
    const double degrees = angle * 180.0 / 3.14159265358979323846;
    if (degrees == 0.0) return;
    moveCamera([degrees](GraphicsCameraState camera) -> std::optional<GraphicsCameraState> {
        std::array<double, 3> axis{};
        for (int index = 0; index < 3; ++index)
            axis[index] = camera.focalPoint[index] - camera.position[index];
        if (!(vectorLength(axis) > 0.0)) return std::nullopt;
        camera.viewUp = rotated(camera.viewUp, axis, -degrees);
        return camera;
    });
}

void RhiViewerWidget::contextMenuEvent(QContextMenuEvent* event)
{
    const bool canStart = m_inspection && m_submittedSize == size() && m_core.submittedCalibratedRange();
    if (!canStart && !m_planeSelection && !m_rangeReference) {
        QRhiWidget::contextMenuEvent(event);
        return;
    }
    if (!m_planeMenu) {
        m_planeMenu = new QMenu(this);
        m_planeMenu->setObjectName(QStringLiteral("GraphicsRangeReferenceMenu"));
        m_startPlane = m_planeMenu->addAction(tr("Set reference plane from 3 points"),
                                              this, &RhiViewerWidget::beginPlaneSelection);
        m_startPlane->setObjectName(QStringLiteral("GraphicsRangeSelectReferencePlane"));
        m_cancelPlane = m_planeMenu->addAction(tr("Cancel plane selection"),
                                               this, &RhiViewerWidget::cancelPlaneSelection);
        m_cancelPlane->setObjectName(QStringLiteral("GraphicsRangeCancelReferencePlane"));
        m_clearPlane = m_planeMenu->addAction(tr("Clear reference plane"),
                                              this, [this] { setRangeInspectionReferencePlane(std::nullopt); });
        m_clearPlane->setObjectName(QStringLiteral("GraphicsRangeClearReferencePlane"));
    }
    m_startPlane->setEnabled(canStart);
    m_cancelPlane->setVisible(m_planeSelection.has_value());
    m_clearPlane->setEnabled(m_rangeReference.has_value());
    m_planeMenu->popup(event->globalPos());
    event->accept();
}

void RhiViewerWidget::beginPlaneSelection()
{
    if (!m_inspection || m_submittedSize != size()) return;
    const auto source = m_core.submittedCalibratedRange();
    if (!source) return;
    m_planeSelection = PlaneSelection{*source};
    reportPlaneProgress();
}

void RhiViewerWidget::cancelPlaneSelection()
{
    m_planeSelection.reset();
    const auto selected = m_rangePick ? m_core.followRangePick(*m_rangePick) : RangePickUpdate{};
    reportInspection(selected.sample ? rangeInspectionText(*selected.sample) : QString{});
}

void RhiViewerWidget::reportPlaneProgress(const QString& reason)
{
    const auto progress = tr("Select reference point %1 of 3 on this frame").arg(m_planeSelection->count + 1U);
    reportInspection(reason.isEmpty() ? progress : reason + QStringLiteral("  ") + progress);
}

void RhiViewerWidget::collectPlanePoint(const std::optional<InspectionSample>& hit)
{
    auto& selection = *m_planeSelection;
    const auto* point = hit ? std::get_if<PickedRangeSample>(&*hit) : nullptr;
    if (!point || point->pixelGridXY || point->lengthUnit == GraphicsLengthUnit::Unspecified || !std::isfinite(point->position[0])
        || !std::isfinite(point->position[1]) || !std::isfinite(point->position[2])) {
        reportPlaneProgress(tr("Pick a visible, calibrated Range sample."));
        return;
    }
    if (point->revision != selection.source.revision || point->anchor.resource != selection.source.resource) {
        m_planeSelection.reset();
        reportInspection(tr("Frame changed. Start again on a paused frame."));
        return;
    }
    const auto collected = selection.points.begin() + selection.count;
    if (std::find(selection.points.begin(), collected, point->position) != collected) {
        reportPlaneProgress(tr("Pick a different sample."));
        return;
    }
    if (selection.count < 2U) {
        selection.points[selection.count++] = point->position;
        reportPlaneProgress();
        return;
    }
    const auto plane = GraphicsReferencePlane::fromThreePoints(selection.points[0], selection.points[1], point->position);
    if (!plane) {
        reportPlaneProgress(tr("These points do not form a plane. Choose a different third point."));
        return;
    }
    m_rangePick = point->anchor;
    m_pick = *point;
    updatePickMarker();
    setRangeInspectionReferencePlane(plane);
}

void RhiViewerWidget::mousePressEvent(QMouseEvent* event)
{
    const auto modifiers = event->modifiers();
    const auto button = event->button();
    const bool pan = (button == Qt::MiddleButton && modifiers == Qt::NoModifier)
        || (button == Qt::LeftButton && modifiers == Qt::ShiftModifier);
    const bool spin = button == Qt::LeftButton && modifiers == Qt::ControlModifier;
    if (m_camera && (pan || spin || (button == Qt::LeftButton && modifiers == Qt::NoModifier))) {
        m_drag = Drag{button, event->position(), pan, spin};
        event->accept();
        return;
    }
    QRhiWidget::mousePressEvent(event);
}

void RhiViewerWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_drag || !(event->buttons() & m_drag->button) || width() <= 0 || height() <= 0) {
        QRhiWidget::mouseMoveEvent(event);
        return;
    }
    const auto delta = event->position() - m_drag->position;
    if (m_drag->moved || delta.manhattanLength() >= QApplication::startDragDistance()) {
        // One inverse screen transform; Qt event Y goes down, the shared
        // projection contract takes a positive up delta in display space.
        const auto world = GraphicsScreenProjection::displayedDeltaToUntransformed(
            m_projection, delta.x(), -delta.y());
        if (m_drag->pan) panCamera(world.x, world.y);
        else if (m_drag->spin) spinCamera(m_drag->position, event->position());
        else rotateCamera(-200.0 * world.x / width(), -200.0 * world.y / height());
        m_drag->position = event->position();
        m_drag->moved = true;
    }
    event->accept();
}

void RhiViewerWidget::wheelEvent(QWheelEvent* event)
{
    const double delta = event->angleDelta().y() ? double(event->angleDelta().y())
                                               : double(event->pixelDelta().y());
    if (!m_camera || !delta || event->modifiers() != Qt::NoModifier) {
        QRhiWidget::wheelEvent(event);
        return;
    }
    zoomCamera(std::pow(1.21, std::clamp(delta / 120.0, -8.0, 8.0)));
    event->accept();
}

void RhiViewerWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_drag && event->button() == m_drag->button) {
        const bool isDrag = m_drag->moved || m_drag->pan;
        m_drag.reset();
        if (isDrag) { event->accept(); return; }
    }
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier && m_inspection) {
        const auto current = m_submittedSize == size() ? m_core.inspect(event->position(), size()) : std::nullopt;
        if (m_planeSelection) {
            event->accept();
            collectPlanePoint(current);
            return;
        }
        m_rangePick.reset();
        m_pick = current;
        updatePickMarker();
        if (current) {
            if (const auto* point = std::get_if<PickedRangeSample>(&*current);
                point && !point->anchor.resource.isEmpty()) m_rangePick = point->anchor;
            reportInspection(inspectionText(*current));
        } else reportInspection({});
        event->accept();
        return;
    }
    QRhiWidget::mouseReleaseEvent(event);
}

void RhiViewerWidget::render(QRhiCommandBuffer* commands)
{
    auto* device = rhi();
    if (!device || device->backend() != expectedBackend || !commands || !renderTarget())
    {
        noteRenderFailure();
        return;
    }
    QElapsedTimer timer;
    if (m_diagnostics) timer.start();
    const bool drawn = m_core.draw(*device, *renderTarget(), *commands, size());
    if (timer.isValid()) m_renderTiming.add(quint64(timer.nsecsElapsed() / 1000));
    if (!drawn)
    {
        noteRenderFailure();
        return;
    }
    m_drawFailed = false;
    m_failedRevision = 0;
    m_encoded = true;
    m_encodedSize = size();
    // Until its upload is complete, the installed content is not in this frame.
    m_encodedUploading = m_core.uploading();
    if (m_encodedUploading) return;
    if (m_installedRevision != m_encodedRevision) {
        // An earlier frame may have been encoded without a submission, for
        // example by an offscreen grab. Settle its revision before the new
        // content takes its place.
        requeueUnsubmittedRevision();
        m_contributions.beginPaintOrRender();
        m_encodedRevision = m_installedRevision;
        m_newContent = true;
    }
}

void RhiViewerWidget::finishSubmission()
{
    if (!std::exchange(m_encoded, false)) return;
    if (!canRenderNow())
    {
        // QRhi submitted to a backing store the user cannot see (the window
        // is covered, minimized or the widget hidden at submission). Do not
        // publish or count it: the queued settle keeps the revision pending
        // for the next exposed draw, which completes it exactly once.
        abandonEncodedFrame();
        queueUnpresentedSettle();
        return;
    }
    m_drawFailed = false;
    m_failedRevision = 0;
    const auto previousInspection = m_core.submittedInspectionRevision();
    m_core.didSubmit();
    m_submittedSize = m_encodedSize;
    const auto submittedInspection = m_core.submittedInspectionRevision();
    const bool newContent = std::exchange(m_newContent,false);
    if (newContent) m_contributions.completeRender(m_counters.get(), true);
    if (m_counters) {
        m_counters->notePaintCall();
        if (newContent) m_counters->noteRenderedFrame();
    }
    flushTargetObservations();
    QPointer<RhiViewerWidget> self(this);
    const bool interruptedPlane = m_planeSelection && submittedInspection != m_planeSelection->source.revision;
    if (interruptedPlane) m_planeSelection.reset();
    std::optional<QString> inspectionMessage;
    if (m_rangePick && submittedInspection != previousInspection) {
        const auto current = m_core.followRangePick(*m_rangePick);
        if (current.sample) m_pick = *current.sample;
        else m_pick.reset();
        // A hidden draw has no submitted inspection source. Keep the
        // organized anchor so a later visible draw of that page can restore it.
        if (submittedInspection && !current.sameResource) {
            if (m_rangeReference && m_rangeReference->resource == m_rangePick->resource)
                m_rangeReference.reset();
            m_rangePick.reset();
            inspectionMessage.emplace();
        } else {
            inspectionMessage = current.sample ? rangeInspectionText(*current.sample)
                                              : tr("Picked sample has no valid point");
        }
    } else if (!m_rangePick && m_pick) {
        if (inspectionRevision(*m_pick) != submittedInspection) {
            // A different/hidden frame retires a direct pick. Recreating only the
            // graphics resources can submit the same visible frame again.
            m_pick.reset();
            inspectionMessage.emplace();
        } else if (auto* vertex = std::get_if<PickedGeometryVertex>(&*m_pick);
                   vertex && m_core.updatePointScalar(*vertex)) {
            // A recolor of the same direct geometry keeps its point identity, but the
            // readout follows the field of this newly submitted draw.
            inspectionMessage = inspectionText(*m_pick);
        }
    }
    updatePickMarker();
    if (inspectionMessage && !interruptedPlane && !m_planeSelection) {
        reportInspection(*inspectionMessage);
        if (!self) return;
    }
    if (interruptedPlane) {
        reportInspection(tr("Frame changed. Start again on a paused frame."));
        if (!self) return;
    }
    if (m_encodedUploading) {
        // Older content was shown again. The next frame uploads the next piece;
        // completion waits for the frame that draws the installed content.
        update();
        return;
    }
    m_renderFinishedOwed = false;
    emit renderFinished();
    if (self) drainPresentationCompletions(m_waiters);
}

void RhiViewerWidget::releaseResources()
{
    m_core.resetGraphics();
    m_submittedSize = {};
    updatePickMarker();
    // An encoded frame can no longer be submitted. The queued settle
    // releases its observers.
    abandonEncodedFrame();
    if (m_contributions.hasCurrentRevision() || !m_waiters.empty()) noteRenderFailure();
}

QWindow* RhiViewerWidget::resolveTopLevelWindowHandle() const
{
    // An embedded widget has no window handle of its own; the handle that
    // governs exposure and minimization is the top-level widget's.
    auto* top = window();
    return top != nullptr ? top->windowHandle() : nullptr;
}

bool RhiViewerWidget::canRenderNow() const
{
    if (!isVisible() || size().isEmpty()) return false;
    if (auto* handle = resolveTopLevelWindowHandle())
    {
        if ((handle->windowState() & Qt::WindowMinimized) == Qt::WindowMinimized) return false;
        const auto visibility = handle->visibility();
        if (visibility == QWindow::Visibility::Hidden
            || visibility == QWindow::Visibility::Minimized)
        {
            return false;
        }
        if (!handle->isExposed()) return false;
    }
    else if (auto* top = window(); top != this && !top->isVisible())
    {
        return false;
    }
    return true;
}

void RhiViewerWidget::trackTopLevelWindow()
{
    QWindow* handle = resolveTopLevelWindowHandle();
    if (handle == m_window) return;
    if (m_window)
    {
        disconnect(m_window.data(), nullptr, this, nullptr);
        m_window->removeEventFilter(this);
    }
    m_window = handle;
    if (handle != nullptr)
    {
        connect(handle, &QWindow::visibilityChanged, this,
                [this](QWindow::Visibility) { onTopLevelWindowChanged(); });
        connect(handle, &QWindow::windowStateChanged, this,
                [this](Qt::WindowStates) { onTopLevelWindowChanged(); });
        // Occlusion changes exposure without a visibility or window-state
        // signal; the filter only observes and never consumes the event.
        handle->installEventFilter(this);
    }
}

bool RhiViewerWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_window.data() && event->type() == QEvent::Expose)
        onTopLevelWindowChanged();
    return QRhiWidget::eventFilter(watched, event);
}

void RhiViewerWidget::onTopLevelWindowChanged()
{
    if (!canRenderNow()) queueUnpresentedSettle();
    else update();
}

void RhiViewerWidget::queueUnpresentedSettle()
{
    if (m_settleQueued) return;
    m_settleQueued = true;
    // Queued, never from inside render(): callbacks may destroy the widget.
    QTimer::singleShot(0, this, [this] { settleUnpresented(); });
}

void RhiViewerWidget::noteRenderFailure()
{
    m_drawFailed = true;
    m_failedRevision = m_contributions.currentRevision();
    queueUnpresentedSettle();
}

void RhiViewerWidget::abandonEncodedFrame()
{
    // Keep the revision for the next draw. When newer content is already
    // installed, the abandoned revision settles as Superseded now, before a
    // draw of the newer one could overwrite it.
    m_encoded = m_newContent = false;
    m_encodedRevision = 0;
    requeueUnsubmittedRevision();
    flushTargetObservations();
}

void RhiViewerWidget::requeueUnsubmittedRevision()
{
    m_contributions.requeuePaintingRevision(m_counters.get());
    // clearData() cannot cancel a revision that is already encoded. Once its
    // frame is abandoned there is nothing left to draw for it.
    if (m_installedRevision == 0)
        m_contributions.clearPending(m_counters.get(),
            graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
}

void RhiViewerWidget::settleUnpresented()
{
    m_settleQueued = false;
    if (!canRenderNow())
    {
        m_drawFailed = false;
        m_failedRevision = 0;
        settleCurrentPresentation(graphics::SourceContributionTracker::TargetState::SkippedHidden);
        return;
    }
    if (m_encoded) return; // frameSubmitted or renderFailed will follow
    if (m_drawFailed && m_failedRevision == m_contributions.currentRevision())
    {
        m_drawFailed = false;
        m_failedRevision = 0;
        settleCurrentPresentation(graphics::SourceContributionTracker::TargetState::Cancelled);
        return;
    }
    // Stale trigger (restored window, superseded failure): attempt the
    // current content once; a fresh failure queues its own settle above.
    m_drawFailed = false;
    m_failedRevision = 0;
    update();
}

void RhiViewerWidget::settleCurrentPresentation(
    const graphics::SourceContributionTracker::TargetState state)
{
    abandonEncodedFrame();
    const std::size_t settled = m_contributions.settlePendingObservers(state);
    const bool emitFinished = settled > 0 || !m_waiters.empty() || m_renderFinishedOwed;
    m_renderFinishedOwed = false;
    flushTargetObservations();
    if (!emitFinished) return;
    QPointer<RhiViewerWidget> self(this);
    emit renderFinished();
    if (self) drainPresentationCompletions(m_waiters);
}

void RhiViewerWidget::hideEvent(QHideEvent* event)
{
    QRhiWidget::hideEvent(event);
    queueUnpresentedSettle();
}

void RhiViewerWidget::showEvent(QShowEvent* event)
{
    QRhiWidget::showEvent(event);
    trackTopLevelWindow();
    if (canRenderNow()) update();
}

void RhiViewerWidget::resizeEvent(QResizeEvent* event)
{
    QRhiWidget::resizeEvent(event);
    // Layout-driven reparenting (docking) reaches descendants as resizes.
    trackTopLevelWindow();
    updatePickMarker();
}

void RhiViewerWidget::changeEvent(QEvent* event)
{
    QRhiWidget::changeEvent(event);
    if (event->type() == QEvent::ParentChange || event->type() == QEvent::WindowStateChange)
    {
        trackTopLevelWindow();
        onTopLevelWindowChanged();
    }
}

void RhiViewerWidget::setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
{
    if (counters) reserveContributionSlots(counters->slotCount());
    m_counters = std::move(counters);
}
void RhiViewerWidget::submitConversion(std::uint64_t revision, std::size_t slot)
{
    m_contributions.submitConversion(revision, slot, m_counters.get());
}
void RhiViewerWidget::submitConversion(std::uint64_t revision, const std::size_t* slotIndices, std::size_t count)
{
    m_contributions.submitConversion(revision, slotIndices, count, m_counters.get());
}
void RhiViewerWidget::discardConversion(std::uint64_t revision,
    graphics::PresentationPaintCounters::ContributionOutcome reason)
{
    m_contributions.discardSubmitted(revision, m_counters.get(), reason);
    flushTargetObservations();
}
void RhiViewerWidget::observeTarget(std::uint64_t revision, graphics::SourceContributionTracker::TargetObserver observer)
{
    if (!observer) return;
    trackTopLevelWindow();
    const bool hidden = !canRenderNow();
    m_contributions.observe(PresentationTargetDispatcher::instance().makeObserver(revision, std::move(observer)),
                            hidden);
    if (!hidden && revision != 0 && m_drawFailed && m_failedRevision == revision)
    {
        // The current revision already failed to draw; do not leave this
        // observer pending until some unrelated repaint.
        static_cast<void>(m_contributions.settlePendingObservers(
            graphics::SourceContributionTracker::TargetState::Cancelled));
    }
    else if (!hidden && revision != 0 && !m_encoded
             && revision == m_contributions.currentRevision()
             && m_contributions.targetState(revision)
                    == graphics::SourceContributionTracker::TargetState::Pending)
    {
        // Still pending for the current revision with no attempt in flight
        // (an earlier attempt may already have settled): schedule one
        // attempt, which settles through the normal success or queued
        // failure path. A permanent failure settles without re-scheduling.
        update();
    }
    flushTargetObservations();
}
void RhiViewerWidget::cancelTargetObservations()
{
    m_contributions.cancelObservations();
    flushTargetObservations();
}
void RhiViewerWidget::flushTargetObservations()
{
    auto completed = m_contributions.takeCompleted();
    if (!completed.empty()) PresentationTargetDispatcher::instance().enqueue(std::move(completed));
}
void RhiViewerWidget::whenRendered(std::function<void()> completion)
{
    if (!completion) return;
    trackTopLevelWindow();
    if (!isVisible()) { completion(); return; }
    m_waiters.push_back(std::move(completion));
    update();
    if (!canRenderNow()) queueUnpresentedSettle();
}

void RhiViewerWidget::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    if (!graphicsSurfaceAppearanceIsValid(options)) return;
    if (options == m_surfaceOptions) return;
    m_surfaceOptions = options;
    m_core.setSurfaceOptions(options);
    if (m_hasTriangles) update();
}
void RhiViewerWidget::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    if (!graphicsPointCloudAppearanceIsValid(options)) return;
    if (options == m_cloudOptions) return;
    m_cloudOptions = options;
    m_core.setPointCloudOptions(options);
    if (m_points && !m_hasTriangles) update();
}
void RhiViewerWidget::setDiagnosticsEnabled(const bool enabled)
{
    if (enabled && !m_diagnostics) m_renderTiming = {};
    m_diagnostics = enabled;
}
void RhiViewerWidget::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const
{
    using Buffers = GraphicsDiagnosticBuffers;
    m_core.visitRetained([&buffers](const DrawPayload& payload, const ScalarChannel* scalars) {
        Buffers::addVector(buffers.spans, payload.vertices, true);
        Buffers::addVector(buffers.spans, payload.indices, true);
        if (scalars) Buffers::addVector(buffers.spans, scalars->values, true);
        if (!payload.source) return;
        if (const auto* image = std::get_if<ScalarImageSource>(&*payload.source))
            Buffers::addImage(buffers.spans, image->image, false);
        else if (const auto* organized = std::get_if<OrganizedSource>(&*payload.source))
            Buffers::addRange(buffers.spans, organized->range, false);
        else {
            const auto& geometry = std::get<GeometryVertexSource>(*payload.source);
            Buffers::addVector(buffers.spans, geometry.xyz, false);
            Buffers::addVector(buffers.spans, geometry.rgb, false);
            Buffers::addVector(buffers.spans, geometry.scalar, false);
            for (const auto& field : geometry.scalarFields) Buffers::addVector(buffers.spans, field.values, false);
        }
    });
}
}
