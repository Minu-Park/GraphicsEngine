#pragma once

/**
 * @file VtkViewWidget.h
 * @brief VTK widget for 3D surface, point cloud, and geometry rendering.
 *
 * Handles RangeFrame surface meshes, PointCloudData, external vtkPolyData, and
 * 3D point inspection. It does not include a 2D image/sequence display path.
 */

#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/vtk/pointcloud/PointCloudRenderPath.h"
#include "graphics/vtk/surface/SurfaceRenderPath.h"

#include <QImage>
#include <QTimer>
#include <QWidget>

#include <optional>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

#include <vtkNew.h>
#include <vtkSmartPointer.h>

class QVBoxLayout;
class QVTKOpenGLNativeWidget;
class vtkActor;
class vtkActor2D;
class vtkCallbackCommand;
class vtkGenericOpenGLRenderWindow;
class vtkPointPicker;
class vtkPolyData;
class vtkPolyDataMapper2D;
class vtkPoints;
class vtkRenderer;

/**
 * @brief 범용 range/point cloud 데이터를 3D로 표시하는 재사용 가능한 Qt 위젯이다.
 *
 * @details
 * VtkViewWidget은 내부에 VTK render window를 보유한 QWidget이며
 * actor 전환, render scheduling, release picking만 담당한다.
 */
class VtkViewWidget final : public QWidget
{
    Q_OBJECT

public:
    enum class PolyDataRenderPath
    {
        Surface,
        PointCloud
    };

    /**
     * @brief VtkViewWidget 인스턴스를 생성하고 VTK 렌더링 객체를 초기화한다.
     *
     * @param parent
     * Qt 부모 위젯이다. null이면 독립 위젯으로 생성된다.
     */
    explicit VtkViewWidget(QWidget* parent = nullptr);

    /**
     * @brief 현재 표시 중인 데이터를 제거하고 빈 장면으로 되돌린다.
     *
     * @details
     * 센서 연결 해제나 새 데이터셋 로딩 전 초기화에 사용한다.
     */
    void clearData();

    /**
     * @brief 공통 RangeFrame 데이터를 받아 3D surface 표현을 갱신한다.
     *
     * @param frame
     * 센서 어댑터가 정규화한 입력 프레임이다. width, height, zValues의 일관성이 맞아야 한다.
     */
    void setRangeFrame(const RangeFrame& frame);
    void setRangeFrame(RangeFrame&& frame);

    /**
     * @brief 공통 PointCloudData를 받아 3D point cloud 표현을 갱신한다.
     *
     * @param cloud
     * 센서 어댑터가 정규화한 point buffer다. xyz는 point count * 3 float 배열이며,
     * rgb가 있으면 같은 point count 기준의 RGB triplet 배열이어야 한다.
     */
    void setPointCloud(const PointCloudData& cloud);
    void setPointCloud(PointCloudData&& cloud);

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
                       std::vector<std::size_t> rowPointStarts);
    void setSurfaceMesh(const SurfaceMeshData& mesh);
    void setSurfaceMesh(SurfaceMeshData&& mesh);
    void setSurfaceRenderOptions(const SurfaceRenderOptions& options);
    [[nodiscard]] const SurfaceRenderOptions& surfaceRenderOptions() const noexcept;
    void setPointCloudRenderOptions(const PointCloudRenderOptions& options);
    [[nodiscard]] const PointCloudRenderOptions& pointCloudRenderOptions() const noexcept;

    /**
     * @brief 외부 polydata를 현재 3D actor에 직접 연결한다.
     *
     * @param polyData
     * 파일 로더나 다른 backend가 생성한 vtkPolyData다.
     */
    void setPolyData(vtkSmartPointer<vtkPolyData> polyData, PolyDataRenderPath renderPath);
    [[nodiscard]] vtkPolyData* currentPolyData() const noexcept;
    [[nodiscard]] QImage captureImage() const;

    /**
     * @brief 현재 카메라를 표시 대상에 맞춰 다시 정렬한다.
     *
     * @details
     * 새 프레임이 들어온 직후나, 사용자가 원래 시점으로 되돌아가고 싶을 때 호출한다.
     */
    void resetCamera();
    void zoomCamera(double factor);
    void rotateCamera(double azimuthDegrees, double elevationDegrees);
    void setInitialViewHint(std::optional<InitialView3D> view);

    void setPointInspectionEnabled(bool enabled);
    [[nodiscard]] bool isPointInspectionEnabled() const noexcept;
    /** Completes after the next VTK render has returned. */
    void whenRendered(std::function<void()> completion);

signals:
    /**
     * @brief 현재 마우스 위치에서 pick된 3D 정보 문자열을 전달한다.
     *
     * @param text
     * point id, 좌표, scalar 등을 포함한 사람이 읽을 수 있는 요약 문자열이다.
     */
    void hoverInfoChanged(const QString& text);
    void renderFinished();

private:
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
     * @brief Qt 레이아웃과 VTK render window 연결을 구성한다.
     *
     * @details
     * 위젯 생성 시 한 번만 호출되며, QWidget 내부에 QVTKOpenGLNativeWidget을 배치한다.
     */
    void initializeWidget();

    /**
     * @brief PointCloudData를 VTK point array에 반영한다.
     *
     * @param cloud
     * 표시할 point cloud다. point count와 RGB 구성 변화가 없으면 VTK 객체를 재생성하지 않고
     * 좌표/RGB raw array만 갱신한다.
     */
    void rebuildPointCloudPipeline(const PointCloudData& cloud);
    void rebuildPointCloudPipeline(PointCloudData&& cloud);

    /**
     * @brief point cloud 적용 전후의 actor, color, camera, render scheduling을 처리한다.
     *
     * @param cloud
     * 이미 검증된 point cloud 입력이다.
     */
    void applyPointCloudData(const PointCloudData& cloud);
    void applyPointCloudData(PointCloudData&& cloud);

    /**
     * @brief 현재 데이터 종류에 맞춰 actor와 pick list를 정리한다.
     */
    void applyActiveActor();

    /**
     * @brief 마우스 left release 위치에서만 3D point picking 정보를 갱신한다.
     */
    void updatePickInfo(const QPoint& widgetPosition);
    void clearPickInfo();
    void setPickMarker(vtkIdType pointId, ActiveActorKind actorKind, const double point[3]);
    bool updatePickMarkerFromActiveData();
    /** Keeps the pick while its grid sample has no point, hiding the marker. */
    void markPickSampleUnavailable();
    /** Returns the grid sample count of the active organized data, or zero. */
    [[nodiscard]] std::size_t organizedSampleCount() const noexcept;
    /** Returns the grid sample shown by an active point, when the data is organized. */
    [[nodiscard]] std::optional<std::size_t> organizedSampleIndex(vtkIdType pointId) const;
    /** Returns the active point showing a grid sample, or -1 when it has none. */
    [[nodiscard]] vtkIdType organizedPointId(std::size_t sampleIndex) const;
    void updatePickMarkerGeometry();
    void setPickMarkerVisibility(bool visible);
    [[nodiscard]] QString pickInfoText(vtkPolyData* activeData, vtkIdType pointId, const double point[3]) const;
    void scheduleRender(bool allowEmpty = false);
    void completeRenderWaiters();
    void beginInteractiveResize();
    [[nodiscard]] bool hasRenderableContent() const noexcept;
    /**
     * @brief Completes a geometry update: fits the camera for first content,
     *        otherwise keeps the camera and refits the clipping range.
     */
    void finishGeometryUpdate(bool firstContent);
    void establishInitialCamera();
    void applyInitialViewHint();
    void captureInitialCamera();

private:
    bool m_pointInspectionEnabled = false;
    bool m_renderQueued = false;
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
    // False while the picked sample has no point in the current frame.
    bool m_pickMarkerResolved = false;
    std::shared_ptr<const RangeFrame> m_pointCloudSource;
    std::vector<std::size_t> m_pointCloudRowStarts;
    ActiveActorKind m_activeActorKind = ActiveActorKind::None;
    CameraState m_initialCamera;
    std::optional<InitialView3D> m_initialViewHint;

    QVBoxLayout* m_layout = nullptr;
    QVTKOpenGLNativeWidget* m_vtkWidget = nullptr;
    QTimer* m_resizeSettledTimer = nullptr;
    QString m_pickInfoText;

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
    SurfaceRenderPath m_surfacePath;
    PointCloudRenderPath m_pointCloudPath;
};
