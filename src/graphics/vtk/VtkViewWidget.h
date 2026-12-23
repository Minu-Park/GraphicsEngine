#pragma once

#include "GraphicsEngineExport.h"
#include "engine/GraphicsDiagnostics.h"

/**
 * @file VtkViewWidget.h
 * @brief VTK widget for 3D surface, point cloud, and geometry rendering.
 *
 * Handles RangeFrame surface meshes, PointCloudData, external vtkPolyData, and
 * 3D point inspection. It does not include a 2D image/sequence display path.
 */

#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/data/GraphicsViewportState.h"
#include "graphics/data/ScreenProjection.h"
#include "graphics/vtk/pointcloud/PointCloudRenderPath.h"
#include "graphics/vtk/surface/SurfaceRenderPath.h"

#include <QImage>
#include <QTimer>
#include <QWidget>

#include <optional>
#include <deque>
#include <functional>
#include "graphics/PresentationPaintCounters.h"

#include <memory>
#include <vector>

#include <vtkNew.h>
#include <vtkSmartPointer.h>

class QVBoxLayout;
class QVTKOpenGLNativeWidget;
struct GraphicsDiagnosticBuffers;
class vtkActor;
class vtkActor2D;
class vtkCallbackCommand;
class vtkGenericOpenGLRenderWindow;
class vtkPointPicker;
class vtkPolyData;
class vtkPolyDataMapper2D;
class vtkPoints;
class vtkRenderer;
class ScreenProjectedInteractorStyle;

/**
 * @brief Reusable Qt widget that shows neutral range, surface, and point-cloud data in 3D.
 *
 * @details The widget owns its VTK render window and is responsible only for
 *          actor selection, render scheduling, and pick-on-release. GUI thread only.
 */
class GRAPHICSENGINE_EXPORT VtkViewWidget final : public QWidget
{
    Q_OBJECT

public:
    /** @brief Enables bounded render timing; a new enable clears the diagnostic epoch. */
    void setDiagnosticsEnabled(bool enabled);
    /** @brief Returns CPU wall time inside VTK Render, excluding GPU completion. */
    QJsonObject diagnosticRenderTiming() const { return m_diagnosticRender.json(); }

    /** @brief Appends retained CPU array spans on the GUI thread for optional diagnostics. */
    void appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const;

    /**
     * @brief Creates the widget and initializes its VTK renderers.
     *
     * @param parent Qt parent widget; a null parent creates a top-level widget.
     */
    explicit VtkViewWidget(QWidget* parent = nullptr);
    ~VtkViewWidget() override;

    /**
     * @brief Removes the displayed data, pick, camera, and view hint.
     *
     * @details Use before a source disconnects or an unrelated dataset loads.
     */
    void clearData();

    /**
     * @brief Shows an organized RangeFrame as a Surface3D height map.
     *
     * @param frame Adapter-normalized frame whose width, height, and zValues agree.
     * @details Invalid input emits a warning and preserves the current scene.
     * @details The first content fits the camera; later frames keep it.
     */
    void setRangeFrame(const RangeFrame& frame, std::uint64_t conversionRevision = 0);
    /** Applies immutable CPU-prepared geometry; GUI thread only. @p source gives the units of the readout. */
    void setPreparedRange(RangeSurfaceGeometry&& geometry, const RangeFrame* source,
                          std::uint64_t conversionRevision = 0);
    /** @brief Displays raw scalar-image values on a pixel-coordinate surface. */
    void setScalarImage(const GraphicsImage& image, std::uint64_t conversionRevision = 0);
    void setRangeFrame(RangeFrame&& frame, std::uint64_t conversionRevision = 0);

    /**
     * @brief Shows a point cloud.
     *
     * @param cloud Adapter-normalized points: `xyz` holds three floats per
     *        point, and optional `rgb` holds one RGB triplet per point.
     * @details Invalid input emits a warning and preserves the current scene.
     * @details The first content fits the camera; later frames keep it.
     */
    void setPointCloud(const PointCloudData& cloud, std::uint64_t conversionRevision = 0);
    void setPointCloud(PointCloudData&& cloud, std::uint64_t conversionRevision = 0);

    /**
     * @brief Displays a point cloud derived from an organized RangeFrame.
     *
     * @param cloud Cloud built from @p source by the row-major derived-cloud rule.
     * @param source Shared source grid, kept until the next point cloud replaces it.
     * @param rowPointStarts First point index of each source row (`height + 1` entries,
     *        the last equal to the point count). A mismatch drops the grid identity.
     *
     * @details A pick then follows the same grid sample in later frames instead
     *          of searching for the nearest point in space.
     */
    void setPointCloud(PointCloudData&& cloud,
                       std::shared_ptr<const RangeFrame> source,
                       std::vector<std::size_t> rowPointStarts,
                       std::uint64_t conversionRevision = 0);
    /** Shows a mesh; invalid input emits a warning and preserves the current scene. */
    void setSurfaceMesh(const SurfaceMeshData& mesh, std::uint64_t conversionRevision = 0);
    void setSurfaceMesh(SurfaceMeshData&& mesh, std::uint64_t conversionRevision = 0);
    /** @brief Applies surface appearance; invalid contract values preserve current options. */
    void setSurfaceRenderOptions(const SurfaceRenderOptions& options);
    [[nodiscard]] const SurfaceRenderOptions& surfaceRenderOptions() const noexcept;
    /** @brief Applies point appearance; invalid contract values preserve current options. */
    void setPointCloudRenderOptions(const PointCloudRenderOptions& options);
    [[nodiscard]] const PointCloudRenderOptions& pointCloudRenderOptions() const noexcept;

    /** @brief Returns the poly data displayed by the active 3D render path. */
    [[nodiscard]] vtkPolyData* currentPolyData() const noexcept;
    [[nodiscard]] QImage captureImage() const;

    /**
     * @brief Restores the initial camera orientation and fits the current content.
     *
     * @details Recomputes center and distance after geometry scale or position changes.
     */
    void resetCamera();
    /** @brief Copies the active camera when renderable content exists; GUI thread only. */
    [[nodiscard]] std::optional<GraphicsCameraState> cameraState() const;
    /** @brief Assigns a validated complete render camera, preserving original geometry and Reset orientation. */
    bool setCameraState(const GraphicsCameraState& state);
    void zoomCamera(double factor);
    void rotateCamera(double azimuthDegrees, double elevationDegrees);
    void setInitialViewHint(std::optional<InitialView3D> view);
    /** Camera basis established for the current content, unaffected by user rotation. */
    [[nodiscard]] std::optional<InitialView3D> establishedView() const;
    [[nodiscard]] InitialView3D currentCameraView() const;
    void setPreserveCameraOnHintChange(bool preserve) noexcept;
    /**
     * @brief Aligns the displayed image to its 2D source grid.
     * @details Installs a camera projection transform, which affects only the
     *          rendered image: world coordinates, picking, exports, and the
     *          stored camera stay in the source frame. The camera is not
     *          replaced or refitted, so a mode switch or a transform change keeps
     *          the user's rotation, pan, and zoom, and Reset returns to the same
     *          orientation. Pointer gestures follow the displayed orientation.
     *          The matrix depends on the viewport aspect and is rebuilt on resize.
     */
    void setScreenProjection(const GraphicsScreenProjection::Transform& transform);
    /** @brief Returns the applied screen projection. */
    [[nodiscard]] const GraphicsScreenProjection::Transform& screenProjection() const noexcept;
    /** @brief Sets the unit of the picked coordinates; Automatic uses the unit of the source. */
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    void setPointInspectionEnabled(bool enabled);
    [[nodiscard]] bool isPointInspectionEnabled() const noexcept;
    /** Completes after the next VTK render has returned. */
    void whenRendered(std::function<void()> completion);
    using TargetState = graphics::SourceContributionTracker::TargetState;
    void observeTarget(std::uint64_t revision, graphics::SourceContributionTracker::TargetObserver observer);
    void cancelTargetObservations();
    void flushTargetObservations();
    /** Observation only: counts completed renders; see PresentationPaintCounters. */
    void setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
    {
        if (counters != nullptr) m_contributionTracker.reserveSlots(counters->slotCount());
        m_paintCounters = std::move(counters);
    }
    void reserveContributionSlots(std::size_t slotCount) { m_contributionTracker.reserveSlots(slotCount); }
    [[nodiscard]] std::uint64_t allocateConversionRevision() noexcept
    {
        return m_contributionTracker.allocateRevision();
    }
    void submitConversion(std::uint64_t revision, std::size_t slotIndex)
    {
        m_contributionTracker.submitConversion(revision, slotIndex, m_paintCounters.get());
    }
    void submitConversion(std::uint64_t revision, const std::size_t* slotIndices, std::size_t count)
    {
        m_contributionTracker.submitConversion(revision, slotIndices, count, m_paintCounters.get());
    }
    void discardConversion(
        std::uint64_t revision,
        graphics::PresentationPaintCounters::ContributionOutcome outcome =
            graphics::PresentationPaintCounters::ContributionOutcome::Superseded)
    {
        m_contributionTracker.discardSubmitted(revision, m_paintCounters.get(), outcome);
        flushTargetObservations();
    }

signals:
    /**
     * @brief Reports the readout of the current 3D pick.
     *
     * @param text Human-readable point ID, coordinates, and scalar or color;
     *        empty when the pick is cleared.
     */
    void hoverInfoChanged(const QString& text);
    void renderFinished();

private:
    bool m_diagnosticsEnabled = false;
    GraphicsDiagnosticTiming m_diagnosticRender;
    // Keep regression access compatible with the compiler's private-member symbols.
    friend class VtkViewWidgetTests;

    struct CameraState
    {
        std::array<double, 3> position{};
        std::array<double, 3> focalPoint{};
        std::array<double, 3> viewUp{};
        std::array<double, 2> windowCenter{};
        std::array<double, 3> viewShear{};
        double viewAngle = 30.0;
        double parallelScale = 1.0;
        bool parallelProjection = false;
        bool useHorizontalViewAngle = false;
        bool valid = false;
    };

    enum class ActiveActorKind
    {
        None,
        Surface,
        PointCloud
    };

    /**
     * @brief Builds the Qt layout and connects the VTK render window.
     *
     * @details Called once from the constructor; places a QVTKOpenGLNativeWidget in this widget.
     */
    void initializeWidget();

    /**
     * @brief Moves point-cloud data into the VTK point arrays.
     *
     * @param cloud Cloud to show. When the point count and RGB layout are
     *        unchanged, only the raw coordinate and color arrays are rebound.
     */
    void rebuildPointCloudPipeline(PointCloudData&& cloud);

    /**
     * @brief Applies a validated point cloud, then updates the actor, camera, and render request.
     */
    void applyPointCloudData(PointCloudData&& cloud, std::uint64_t conversionRevision = 0);

    /**
     * @brief Selects the actor and pick list for the data kind now present.
     */
    void applyActiveActor();

    /**
     * @brief Returns the poly data shown by the active render path.
     * @return Active data, or null when no render path holds points.
     */
    [[nodiscard]] vtkPolyData* activePolyData() const noexcept;

    /** @brief Rebuilds the picker list from the active render path and inspection mode. */
    void syncPickList();

    /**
     * @brief Picks the 3D point under a left-button release position.
     */
    void updatePickInfo(const QPoint& widgetPosition);
    void clearPickInfo();
    void setPickMarker(vtkIdType pointId, ActiveActorKind actorKind, const double point[3]);
    bool updatePickMarkerFromActiveData();
    /** Keeps the pick while its grid sample has no point, hiding the marker. */
    void markPickSampleUnavailable();
    /** Returns the grid sample count of the active organized data, or zero. */
    /** @brief Returns the active organized grid dimensions, or an empty size. */
    [[nodiscard]] QSize organizedGridSize() const noexcept;
    /** @brief Records a picked sample's row and column independently of the current stride. */
    void rememberPickSample(vtkIdType pointId);
    /** Returns the grid sample shown by an active point, when the data is organized. */
    [[nodiscard]] std::optional<std::size_t> organizedSampleIndex(vtkIdType pointId) const;
    /** Returns the active point showing a grid sample, or -1 when it has none. */
    [[nodiscard]] vtkIdType organizedPointId(std::size_t sampleIndex) const;
    /** @brief Units of a readout; Unspecified means bare numbers. */
    struct ReadoutUnits
    {
        GraphicsLengthUnit source = GraphicsLengthUnit::Unspecified; // Shown for Automatic.
        GraphicsLengthUnit geometry = GraphicsLengthUnit::Unspecified; // Of the VTK points.
        bool pixelGridXY = false;
    };
    /** Range geometry is built in millimetres; a direct cloud or mesh keeps its own unit. */
    [[nodiscard]] static ReadoutUnits rangeReadoutUnits(const RangeFrame* source) noexcept;
    void updatePickMarkerGeometry();
    void setPickMarkerVisibility(bool visible);
    [[nodiscard]] QString pickInfoText(vtkPolyData* activeData, vtkIdType pointId, const double point[3]) const;
    void scheduleRender(bool allowEmpty = false);
    /** @brief Rebuilds the camera projection matrix for the current viewport size. */
    void applyScreenProjectionMatrix();
    /** @brief Rebuilds the projection only when the viewport size changed. */
    void refreshScreenProjectionForViewport();
    void completeRenderWaiters();
    std::shared_ptr<graphics::PresentationPaintCounters> m_paintCounters;
    graphics::PaintRevision m_paintRevision;
    graphics::SourceContributionTracker m_contributionTracker;
    void beginInteractiveResize();
    [[nodiscard]] bool hasRenderableContent() const noexcept;
    /**
     * @brief Completes a geometry update: fits the camera for first content,
     *        otherwise keeps the camera and refits the clipping range.
     */
    void finishGeometryUpdate(bool firstContent, std::uint64_t conversionRevision = 0);
    void establishInitialCamera();
    void applyInitialViewHint();
    void captureInitialCamera();

private:
    bool m_pointInspectionEnabled = false;
    bool m_renderQueued = false;
    /** Strongest allow-empty request coalesced into the queued render; taken when it runs. */
    bool m_pendingRenderAllowEmpty = false;
    std::deque<std::function<void()>> m_renderCompletions;
    bool m_resizeInProgress = false;
    bool m_hasPickMarker = false;
    /** Set when live geometry changed under a kept camera; consumed at render start. */
    bool m_clippingRefitPending = false;
    vtkIdType m_pickMarkerPointId = -1;
    ActiveActorKind m_pickMarkerActorKind = ActiveActorKind::None;
    std::array<double, 3> m_pickMarkerPosition{};
    // The user's picked location. Tracking never moves it, so repeated nearest
    // searches cannot walk the marker away from the original pick.
    std::array<double, 3> m_pickAnchor{};
    // Grid identity of the pick when the active data came from a RangeFrame.
    std::optional<std::size_t> m_pickSampleIndex;
    std::optional<QPoint> m_pickGridPosition;
    // False while the picked sample has no point in the current frame.
    bool m_pickMarkerResolved = false;
    std::shared_ptr<const RangeFrame> m_pointCloudSource;
    std::vector<std::size_t> m_pointCloudRowStarts;
    ActiveActorKind m_activeActorKind = ActiveActorKind::None;
    CameraState m_initialCamera;
    double m_initialDistanceScale = 1.0;
    std::optional<InitialView3D> m_initialViewHint;
    bool m_preserveCameraOnHintChange = false;
    /** Applied screen projection; identity means the image is untransformed. */
    GraphicsScreenProjection::Transform m_screenProjection;
    bool m_screenProjectionInitialized = false;
    /** Viewport size the installed projection matrix was built for. */
    std::array<int, 2> m_screenProjectionSize{};

    QVBoxLayout* m_layout = nullptr;
    QVTKOpenGLNativeWidget* m_vtkWidget = nullptr;
    QTimer* m_resizeSettledTimer = nullptr;
    QString m_pickInfoText;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    ReadoutUnits m_readoutUnits;

    vtkSmartPointer<vtkGenericOpenGLRenderWindow> m_renderWindow;
    vtkSmartPointer<vtkRenderer> m_renderer;
    vtkSmartPointer<vtkRenderer> m_pickMarkerRenderer;
    vtkSmartPointer<vtkCallbackCommand> m_renderStartCallback;
    vtkSmartPointer<vtkPolyData> m_pickMarkerOuterData;
    vtkSmartPointer<vtkPolyData> m_pickMarkerHaloData;
    vtkSmartPointer<vtkPolyData> m_pickMarkerCoreData;
    vtkSmartPointer<vtkPolyDataMapper2D> m_pickMarkerOuterMapper;
    vtkSmartPointer<vtkPolyDataMapper2D> m_pickMarkerHaloMapper;
    vtkSmartPointer<vtkPolyDataMapper2D> m_pickMarkerCoreMapper;
    vtkSmartPointer<vtkActor2D> m_pickMarkerOuterActor;
    vtkSmartPointer<vtkActor2D> m_pickMarkerHaloActor;
    vtkSmartPointer<vtkActor2D> m_pickMarkerActor;
    vtkSmartPointer<vtkPointPicker> m_pointPicker;
    ScreenProjectedInteractorStyle* m_interactorStyle = nullptr;
    SurfaceRenderPath m_surfacePath;
    PointCloudRenderPath m_pointCloudPath;
};
