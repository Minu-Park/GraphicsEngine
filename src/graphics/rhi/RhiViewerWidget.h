#pragma once

#include "RhiDrawCore.h"
#include "data/GraphicsReferencePlane.h"
#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "engine/GraphicsDiagnostics.h"
#include "graphics/PresentationPaintCounters.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QJsonObject>
#include <QPointer>
#include <QRhiWidget>
#include <deque>

// Internal renderer class: shared Windows consumers need an import declaration
// for its static Qt metadata, which automatic function exports do not cover.
#if defined(_WIN32) && defined(GRAPHICSENGINE_RHI_VIEWER_IMPORT)
#  define GE_RHI_VIEWER_DLLIMPORT __declspec(dllimport)
#else
#  define GE_RHI_VIEWER_DLLIMPORT
#endif

struct GraphicsDiagnosticBuffers;
class QAction;
class QContextMenuEvent;
class QHideEvent;
class QMenu;
class QMouseEvent;
class QResizeEvent;
class QShowEvent;
class QWheelEvent;
class QWindow;

namespace ge::rhi
{
// The existing Viewer's experimental 3D widget, selected at build time.
// It only owns drawing, camera and render receipts, never source admission.
class GE_RHI_VIEWER_DLLIMPORT RhiViewerWidget final : public QRhiWidget
{
    Q_OBJECT
    Q_PROPERTY(qulonglong stagedInspectionRevision READ stagedInspectionRevision)
    Q_PROPERTY(qulonglong submittedInspectionRevision READ submittedInspectionRevision)

public:
    explicit RhiViewerWidget(QWidget* parent = nullptr);

    void setScalarImage(const GraphicsImage&, std::uint64_t revision);
    bool setPreparedRange(OrganizedSource::SurfaceTopology, std::shared_ptr<const RangeFrame>,
                          std::uint64_t revision);
    /** Installs a payload packed off the GUI thread; stamps the inspection
     *  revision and resource here, then presents it without copying vertices. */
    bool installPreparedDrawPayload(std::optional<DrawPayload> payload, std::uint64_t revision);
    void setRangeFrame(RangeFrame&&, std::uint64_t revision);
    void setPointCloud(PointCloudData&&, std::uint64_t revision);
    void setPointCloud(PointCloudData&&, std::shared_ptr<const RangeFrame>,
                       std::vector<std::size_t>, std::uint64_t revision);
    void setSurfaceMesh(SurfaceMeshData&&, std::uint64_t revision);
    void clearData();
    [[nodiscard]] bool hasTriangles() const noexcept { return m_hasTriangles; }

    void setSurfaceRenderOptions(const SurfaceRenderOptions&);
    [[nodiscard]] const SurfaceRenderOptions& surfaceRenderOptions() const noexcept { return m_surfaceOptions; }
    void setPointCloudRenderOptions(const PointCloudRenderOptions&);
    [[nodiscard]] const PointCloudRenderOptions& pointCloudRenderOptions() const noexcept { return m_cloudOptions; }
    void setInitialViewHint(std::optional<InitialView3D> hint);
    [[nodiscard]] std::optional<InitialView3D> establishedView() const { return m_established; }
    [[nodiscard]] InitialView3D currentCameraView() const;
    void setPreserveCameraOnHintChange(bool preserve) noexcept { m_preserveHint = preserve; }
    void setScreenProjection(const GraphicsScreenProjection::Transform&);
    [[nodiscard]] const auto& screenProjection() const noexcept { return m_projection; }
    [[nodiscard]] std::optional<GraphicsCameraState> cameraState() const { return m_camera; }
    bool setCameraState(const GraphicsCameraState&);
    /**
     * @brief Rotates the camera and then moves it closer by @p dollyFactor, as one change.
     * @return false, with the camera unchanged, when there is no camera or the result cannot be drawn.
     */
    bool adjustCamera(double azimuth, double elevation, double dollyFactor);
    void rotateCamera(double azimuth, double elevation);
    void zoomCamera(double factor);
    void resetCamera();
    void setNextRangeInspectionResource(QString resource) { m_nextRangeInspectionResource = std::move(resource); }
    bool setRangeInspectionReferencePlane(std::optional<GraphicsReferencePlane> plane);
    void setPointInspectionEnabled(bool enabled);
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    [[nodiscard]] bool isPointInspectionEnabled() const noexcept { return m_inspection; }

    void setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters>);
    void reserveContributionSlots(std::size_t count) { m_contributions.reserveSlots(count); }
    [[nodiscard]] std::uint64_t allocateConversionRevision() noexcept
    { return m_contributions.allocateRevision(); }
    void submitConversion(std::uint64_t, std::size_t);
    void submitConversion(std::uint64_t, const std::size_t*, std::size_t);
    void discardConversion(std::uint64_t, graphics::PresentationPaintCounters::ContributionOutcome);
    void observeTarget(std::uint64_t, graphics::SourceContributionTracker::TargetObserver);
    void cancelTargetObservations();
    void flushTargetObservations();
    void whenRendered(std::function<void()>);
    /** A new enable clears the earlier render times. */
    void setDiagnosticsEnabled(bool enabled);
    /** CPU wall time that render() needs to upload and encode a frame, without the GPU. */
    [[nodiscard]] QJsonObject diagnosticRenderTiming() const { return m_renderTiming.json(); }
    /** Appends the CPU arrays that the view retains. */
    void appendDiagnosticBuffers(GraphicsDiagnosticBuffers&) const;
    [[nodiscard]] qulonglong stagedInspectionRevision() const noexcept { return m_staged; }
    [[nodiscard]] qulonglong submittedInspectionRevision() const { return m_core.submittedInspectionRevision(); }

signals:
    void hoverInfoChanged(const QString&);
    void renderFinished();

protected:
    void render(QRhiCommandBuffer*) override;
    void releaseResources() override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void hideEvent(QHideEvent*) override;
    void showEvent(QShowEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void changeEvent(QEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;

private:
    void present(std::optional<DrawPayload>, std::uint64_t revision);
    void finishSubmission();
    [[nodiscard]] bool canRenderNow() const;
    [[nodiscard]] QWindow* resolveTopLevelWindowHandle() const;
    void trackTopLevelWindow();
    void onTopLevelWindowChanged();
    void queueUnpresentedSettle();
    void settleUnpresented();
    void settleCurrentPresentation(graphics::SourceContributionTracker::TargetState state);
    void noteRenderFailure();
    void abandonEncodedFrame();
    void requeueUnsubmittedRevision();
    void reportInspection(const QString&);
    void updatePickMarker();
    void beginPlaneSelection();
    void cancelPlaneSelection();
    void collectPlanePoint(const std::optional<InspectionSample>&);
    void reportPlaneProgress(const QString& reason = {});
    [[nodiscard]] QString rangeInspectionText(const PickedRangeSample&) const;
    [[nodiscard]] QString inspectionText(const InspectionSample&) const;
    void panCamera(double dx, double dy);
    void spinCamera(const QPointF& previous, const QPointF& current);
    struct ContentBounds
    {
        std::array<double,3> center{};
        std::array<double,3> halfExtent{};
    };
    [[nodiscard]] static ContentBounds contentBounds(const DrawPayload&);
    // A gesture; no value when it does not apply to that camera. Older geometry
    // stays visible during an upload and moves with the same gesture.
    using CameraGesture = std::function<std::optional<GraphicsCameraState>(GraphicsCameraState)>;
    bool moveCamera(const CameraGesture&);
    [[nodiscard]] GraphicsCameraState fittedCamera() const;
    [[nodiscard]] GraphicsCameraState withContentClipping(GraphicsCameraState, const ContentBounds&) const;

    struct Drag
    {
        Qt::MouseButton button;
        QPointF position;
        bool pan;
        bool spin = false;
        bool moved = false;
    };
    std::optional<Drag> m_drag;
    DrawCore m_core;
    std::optional<GraphicsCameraState> m_camera;
    std::optional<InitialView3D> m_hint;
    std::optional<InitialView3D> m_established;
    GraphicsScreenProjection::Transform m_projection;
    ContentBounds m_bounds;
    std::size_t m_points = 0;
    std::uint64_t m_staged = 0;
    std::uint64_t m_internalRevision = 0;
    std::uint64_t m_encodedRevision = 0;
    std::uint64_t m_installedRevision = 0;
    QSize m_encodedSize;
    QSize m_submittedSize;
    bool m_hasTriangles = false;
    bool m_encoded = false;
    bool m_encodedUploading = false; // The encoded frame still shows older content.
    bool m_newContent = false;
    bool m_drawFailed = false;
    bool m_settleQueued = false;
    bool m_renderFinishedOwed = false;
    std::uint64_t m_failedRevision = 0;
    QPointer<QWindow> m_window;
    bool m_inspection = true;
    bool m_diagnostics = false;
    GraphicsDiagnosticTiming m_renderTiming;
    bool m_preserveHint = false;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    QString m_lastInspection;
    QString m_nextRangeInspectionResource;
    std::optional<RangePickAnchor> m_rangePick;
    std::optional<InspectionSample> m_pick;
    QWidget* m_pickMarker = nullptr;
    struct RangeReference
    {
        QString resource;
        GraphicsReferencePlane plane;
    };
    std::optional<RangeReference> m_rangeReference;
    struct PlaneSelection
    {
        SubmittedCalibratedRange source;
        std::array<std::array<double, 3>, 2> points{};
        std::size_t count = 0;
    };
    std::optional<PlaneSelection> m_planeSelection;
    QMenu* m_planeMenu = nullptr;
    QAction* m_startPlane = nullptr;
    QAction* m_cancelPlane = nullptr;
    QAction* m_clearPlane = nullptr;
    SurfaceRenderOptions m_surfaceOptions;
    PointCloudRenderOptions m_cloudOptions;
    std::shared_ptr<graphics::PresentationPaintCounters> m_counters;
    graphics::SourceContributionTracker m_contributions;
    std::deque<std::function<void()>> m_waiters;
};
}

#undef GE_RHI_VIEWER_DLLIMPORT
