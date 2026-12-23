#pragma once

#include "GraphicsEngineExport.h"
#include "data/GraphicsReferencePlane.h"

/**
 * @file View3DBackend.h
 * @brief 3D backend adapter for GraphicsViewer.
 *
 * Hosts the RHI 3D renderer and forwards Surface3D and PointCloud3D payloads
 * to it.
 * This backend does not process 2D image sequences.
 */

#include "graphics/PresentationPaintCounters.h"
#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/data/ScreenProjection.h"

#include <QString>
#include <QJsonObject>
#include <QImage>
#include <QSize>
#include <QWidget>

#include <cstdint>
#include <cstddef>
#include <optional>
#include <utility>
#include <functional>
#include <memory>
#include <vector>

struct GraphicsDiagnosticBuffers;
struct GraphicsViewerPreparedRange;
struct GraphicsViewerPreparedDrawPayload;
enum class GraphicsViewerDrawFailure;
class QAction;
namespace ge::rhi { class RhiViewerWidget; }

class GRAPHICSENGINE_EXPORT View3DBackend final : public QWidget
{
    Q_OBJECT

public:
    /** @brief Controls optional bounded CPU render diagnostics on the GUI thread. */
    void setDiagnosticsEnabled(bool enabled);
    /** @brief Returns render timing accumulated during the current diagnostic epoch. */
    QJsonObject diagnosticRenderTiming() const;
    /** @brief Appends owned renderer CPU buffer spans without copying payloads. */
    void appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const;

    explicit View3DBackend(QWidget* parent = nullptr);

    void setRangeFrame(const RangeFrame& frame, std::uint64_t conversionRevision = 0);
    /** Binds prepared organized Surface arrays on the GUI thread. */
    void setPreparedRange(GraphicsViewerPreparedRange&& geometry, std::shared_ptr<const RangeFrame> source,
                          std::uint64_t conversionRevision = 0);
    /** Installs a Surface payload packed on the derived worker; the extent
     *  carries the status text. Returns true when a frame was installed. */
    bool setPreparedRangePayload(std::pair<int, int> extent,
                                 std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload,
                                 std::uint64_t conversionRevision = 0);
    /** @brief Displays an image surface with pixel X/Y and unmodified scalar Z. */
    void setScalarImage(const GraphicsImage& image, std::uint64_t conversionRevision = 0);
    void setRangeFrame(RangeFrame&& frame, std::uint64_t conversionRevision = 0);
    void setPointCloud(const PointCloudData& cloud, std::uint64_t conversionRevision = 0);
    void setPointCloud(PointCloudData&& cloud, std::uint64_t conversionRevision = 0);
    /**
     * @brief Displays a point cloud derived from @p source so picks follow grid samples.
     * @param rowPointStarts Row table from `RangeFrameGeometryBuilder::buildPointCloud()`.
     */
    void setPointCloud(PointCloudData&& cloud,
                       std::shared_ptr<const RangeFrame> source,
                       std::vector<std::size_t> rowPointStarts,
                       std::uint64_t conversionRevision = 0);
    /** Installs an organized PointCloud payload packed on the derived worker. */
    void setPointCloudPayload(std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload,
                              std::uint64_t conversionRevision = 0);
    /** Installs a directly supplied mesh or image surface packed on the derived worker. */
    void setSurfaceMeshPayload(std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload,
                               std::uint64_t conversionRevision = 0);
    void setScalarImagePayload(QSize extent, std::shared_ptr<GraphicsViewerPreparedDrawPayload> payload,
                               std::uint64_t conversionRevision = 0);
    void setSurfaceMesh(const SurfaceMeshData& mesh, std::uint64_t conversionRevision = 0);
    void setSurfaceMesh(SurfaceMeshData&& mesh, std::uint64_t conversionRevision = 0);
    /** Completes after the next 3D render has returned. */
    void whenPresented(std::function<void()> completion);
    [[nodiscard]] std::uint64_t targetSerial() const noexcept { return m_targetSerial; }
    void observeTarget(std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer);
    void cancelTargetObservations();
    void setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters);
    void reserveContributionSlots(std::size_t slotCount);
    [[nodiscard]] std::uint64_t allocateConversionRevision() noexcept;
    void submitConversion(std::uint64_t revision, std::size_t slotIndex);
    void submitConversion(std::uint64_t revision, const std::size_t* slotIndices, std::size_t count);
    void discardConversion(
        std::uint64_t revision,
        graphics::PresentationPaintCounters::ContributionOutcome outcome =
            graphics::PresentationPaintCounters::ContributionOutcome::Superseded);
    void setSurfaceRenderOptions(const SurfaceRenderOptions& options);
    [[nodiscard]] const SurfaceRenderOptions& surfaceRenderOptions() const noexcept;
    void setPointCloudRenderOptions(const PointCloudRenderOptions& options);
    [[nodiscard]] const PointCloudRenderOptions& pointCloudRenderOptions() const noexcept;
    void setInitialViewHint(std::optional<InitialView3D> view);
    [[nodiscard]] std::optional<InitialView3D> establishedView() const;
    [[nodiscard]] InitialView3D currentCameraView() const;
    void setPreserveCameraOnHintChange(bool preserve) noexcept;
    /** @brief Applies the screen projection shared by both 3D views of one source grid. */
    void setScreenProjection(const GraphicsScreenProjection::Transform& transform);
    [[nodiscard]] const GraphicsScreenProjection::Transform& screenProjection() const noexcept;
    void clearData();
    /** Clears the view and states why the newest geometry is not shown. */
    void clearData(GraphicsViewerDrawFailure reason);
    void resetView();
    /** @brief Copies the active camera without sharing renderer objects or geometry. */
    [[nodiscard]] std::optional<GraphicsCameraState> cameraState() const;
    /** @brief Assigns a validated complete camera through the owning 3D renderer. */
    bool setCameraState(const GraphicsCameraState& state);
    /** @brief Applies existing camera rotation and dolly paths; GUI thread only. */
    void adjustCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor);
    bool setRangeInspectionReferencePlane(std::optional<GraphicsReferencePlane> plane);
    /** @brief Sets the unit of the picked coordinates in hoverInfoChanged(). */
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    void setPointInspectionEnabled(bool enabled);
    [[nodiscard]] bool isPointInspectionEnabled() const noexcept;

    [[nodiscard]] QString statusSummary() const;
    [[nodiscard]] QAction* actionZoomIn() const noexcept;
    [[nodiscard]] QAction* actionZoomOut() const noexcept;
    [[nodiscard]] QAction* actionResetView() const noexcept;
    [[nodiscard]] QAction* actionRotationSeparator() const noexcept;
    [[nodiscard]] QAction* actionRotateLeft() const noexcept;
    [[nodiscard]] QAction* actionRotateRight() const noexcept;
    [[nodiscard]] QAction* actionRotateUp() const noexcept;
    [[nodiscard]] QAction* actionRotateDown() const noexcept;

signals:
    /**
     * @brief Reports the current 3D hover or pick readout to the engine.
     *
     * @param text Summary of the point ID, coordinates, and scalar value;
     *        empty when nothing is picked.
     */
    void hoverInfoChanged(const QString& text);
    void renderFinished();

private:
    friend class GraphicsViewer;
    void setNextRangeInspectionResource(QString);
    std::uint64_t m_targetSerial = 0;
    ge::rhi::RhiViewerWidget* m_widget = nullptr;
    QAction* m_actionZoomIn = nullptr;
    QAction* m_actionZoomOut = nullptr;
    QAction* m_actionResetView = nullptr;
    QAction* m_actionRotationSeparator = nullptr;
    QAction* m_actionRotateLeft = nullptr;
    QAction* m_actionRotateRight = nullptr;
    QAction* m_actionRotateUp = nullptr;
    QAction* m_actionRotateDown = nullptr;
    /** Replaces the status text after a failed packing; false when there is no reason to report. */
    bool reportDrawFailure(GraphicsViewerDrawFailure reason);

    QString m_statusSummary;
    std::size_t m_statusPointCount = 0;
    bool m_statusIsPointCloud = false;
    bool m_preserveCameraOnHintChange = false;
};
