#pragma once

#include "GraphicsEngineExport.h"

/**
 * @file VtkViewBackend.h
 * @brief 3D VTK backend adapter for GraphicsEngine.
 *
 * Forwards Surface3D, PointCloud3D, and geometry file input to VtkViewWidget.
 * This backend does not process 2D image sequences.
 */

#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QString>
#include <QJsonObject>
#include <QImage>
#include <QWidget>

#include <cstdint>
#include <cstddef>
#include <optional>
#include <functional>
#include <memory>
#include <vector>

#include <vtkSmartPointer.h>

struct GraphicsDiagnosticBuffers;
class QAction;
class VtkViewWidget;
class vtkPolyData;

class GRAPHICSENGINE_EXPORT VtkViewBackend final : public QWidget
{
    Q_OBJECT

public:
    /** @brief Controls optional bounded CPU render diagnostics on the GUI thread. */
    void setDiagnosticsEnabled(bool enabled);
    /** @brief Returns render timing accumulated during the current diagnostic epoch. */
    QJsonObject diagnosticRenderTiming() const;
    /** @brief Appends owned renderer CPU buffer spans without copying payloads. */
    void appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const;
    enum class GeometryFileKind
    {
        None,
        Surface,
        PointCloud
    };

    enum class GeometryLoadStatus
    {
        Success,
        Failure,
        Cancelled
    };

    explicit VtkViewBackend(QWidget* parent = nullptr);

    void setRangeFrame(const RangeFrame& frame);
    /** @brief Displays an image surface with pixel X/Y and unmodified scalar Z. */
    void setScalarImage(const GraphicsImage& image);
    void setRangeFrame(RangeFrame&& frame);
    void setPointCloud(const PointCloudData& cloud);
    void setPointCloud(PointCloudData&& cloud);
    /**
     * @brief Displays a point cloud derived from @p source so picks follow grid samples.
     * @param rowPointStarts Row table from `RangeFrameGeometryBuilder::buildPointCloud()`.
     */
    void setPointCloud(PointCloudData&& cloud,
                       std::shared_ptr<const RangeFrame> source,
                       std::vector<std::size_t> rowPointStarts);
    void setSurfaceMesh(const SurfaceMeshData& mesh);
    void setSurfaceMesh(SurfaceMeshData&& mesh);
    /** Completes after the next VTK render has returned. */
    void whenPresented(std::function<void()> completion);
    void setSurfaceRenderOptions(const SurfaceRenderOptions& options);
    [[nodiscard]] const SurfaceRenderOptions& surfaceRenderOptions() const noexcept;
    void setPointCloudRenderOptions(const PointCloudRenderOptions& options);
    [[nodiscard]] const PointCloudRenderOptions& pointCloudRenderOptions() const noexcept;
    void setInitialViewHint(std::optional<InitialView3D> view);
    [[nodiscard]] std::optional<PointCloudData> currentPointCloudData() const;
    [[nodiscard]] std::optional<SurfaceMeshData> currentSurfaceMeshData() const;
    [[nodiscard]] QImage captureImage() const;
    bool loadGeometryFile(const QString& filePath);
    [[nodiscard]] static bool canLoadGeometryFile(const QString& filePath);
    void clearData();
    void resetView();
    /** @brief Copies the active camera without sharing VTK objects or geometry. */
    [[nodiscard]] std::optional<GraphicsCameraState> cameraState() const;
    /** @brief Assigns a validated complete camera through the owning VTK widget. */
    bool setCameraState(const GraphicsCameraState& state);
    /** @brief Applies existing camera rotation and dolly paths; GUI thread only. */
    void adjustCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor);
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
    void loadingStarted(std::uint64_t token);
    void renderFinished();
    void loadingFinished(std::uint64_t token,
                         GeometryLoadStatus status,
                         GeometryFileKind kind,
                         qint64 pointCount,
                         qint64 cellCount);

private:
    void cancelGeometryLoad();

    VtkViewWidget* m_widget = nullptr;
    QAction* m_actionZoomIn = nullptr;
    QAction* m_actionZoomOut = nullptr;
    QAction* m_actionResetView = nullptr;
    QAction* m_actionRotationSeparator = nullptr;
    QAction* m_actionRotateLeft = nullptr;
    QAction* m_actionRotateRight = nullptr;
    QAction* m_actionRotateUp = nullptr;
    QAction* m_actionRotateDown = nullptr;
    QString m_statusSummary;
    std::size_t m_statusPointCount = 0;
    std::uint64_t m_geometryLoadSerial = 0;
    std::optional<std::uint64_t> m_activeGeometryLoadToken;
    vtkSmartPointer<vtkPolyData> m_loadedSourcePolyData;
    bool m_statusIsPointCloud = false;
};
