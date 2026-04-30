#pragma once

/**
 * @file VtkViewWidget.h
 * @brief VTK widget for 3D surface, point cloud, and geometry rendering.
 *
 * Handles RangeFrame surface meshes, PointCloudData, external vtkPolyData, and
 * 3D point inspection. It does not include a 2D image/sequence display path.
 */

#include "graphics/data/GraphicsData.h"
#include "graphics/vtk/pointcloud/PointCloudRenderPath.h"

#include <QTimer>
#include <QWidget>

#include <optional>
#include <vector>

#include <vtkNew.h>
#include <vtkSmartPointer.h>

class QVBoxLayout;
class QVTKOpenGLNativeWidget;
class vtkActor;
class vtkGenericOpenGLRenderWindow;
class vtkCellArray;
class vtkFloatArray;
class vtkLookupTable;
class vtkPointPicker;
class vtkPolyData;
class vtkPolyDataMapper;
class vtkPoints;
class vtkRenderer;

/**
 * @brief 범용 range/point cloud 데이터를 3D로 표시하는 재사용 가능한 Qt 위젯이다.
 *
 * @details
 * VtkViewWidget은 내부에 VTK render window를 보유한 QWidget이며,
 * QMainWindow, QDockWidget, custom panel 등 어느 Qt 컨테이너에도 붙일 수 있도록 설계한다.
 * 현재 단계에서는 최소 뼈대에 집중하고, 이후 센서별 adapter와 전처리 파이프라인을 연결한다.
 */
class VtkViewWidget final : public QWidget
{
    Q_OBJECT

public:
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
     * @brief 외부 polydata를 현재 3D actor에 직접 연결한다.
     *
     * @param polyData
     * 파일 로더나 다른 backend가 생성한 vtkPolyData다.
     */
    void setPolyData(vtkSmartPointer<vtkPolyData> polyData);

    /**
     * @brief 현재 카메라를 표시 대상에 맞춰 다시 정렬한다.
     *
     * @details
     * 새 프레임이 들어온 직후나, 사용자가 원래 시점으로 되돌아가고 싶을 때 호출한다.
     */
    void resetCamera();
    void zoomCamera(double factor);
    void rotateCamera(double azimuthDegrees, double elevationDegrees);

    void setPointInspectionEnabled(bool enabled);
    [[nodiscard]] bool isPointInspectionEnabled() const noexcept;

signals:
    /**
     * @brief 현재 마우스 위치에서 pick된 3D 정보 문자열을 전달한다.
     *
     * @param text
     * point id, 좌표, scalar 등을 포함한 사람이 읽을 수 있는 요약 문자열이다.
     */
    void hoverInfoChanged(const QString& text);

private:
    struct CameraState
    {
        std::array<double, 3> position{};
        std::array<double, 3> focalPoint{};
        std::array<double, 3> viewUp{};
        double viewAngle = 30.0;
        double parallelScale = 1.0;
        bool parallelProjection = false;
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
     * @brief 3D용 surface polydata를 현재 RangeFrame 기준으로 다시 생성한다.
     *
     * @details
     * 정규 격자 데이터를 삼각형 표면으로 바꾸며, invalid 셀이 포함된 영역은 가능한 한 연결을 피한다.
     */
    void rebuildSurfacePipeline(const RangeFrame& frame);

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

    void invalidateSurfaceCache();

    /**
     * @brief drag/rotate/pan 등 현재 포인터 interaction 중인지 반환한다.
     */
    [[nodiscard]] bool isPointerInteractionActive() const noexcept;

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
    void updatePickMarkerFromActiveData();
    [[nodiscard]] QString pickInfoText(vtkPolyData* activeData, vtkIdType pointId, const double point[3]) const;
    void scheduleRender(bool allowEmpty = false);
    void beginInteractiveResize();

    /**
     * @brief wheel zoom 같은 짧은 카메라 조작 동안 stream frame 적용을 일시 중지한다.
     *
     * @details
     * QVTK interactor의 카메라 render와 live point-cloud VTK buffer 갱신이 같은 GUI/OpenGL
     * thread에서 경쟁하지 않도록 transient interaction 상태를 켠다.
     */
    void beginTransientCameraInteraction();

    /**
     * @brief 짧은 카메라 조작이 끝난 뒤 live point-cloud 적용을 다시 허용한다.
     *
     * @details
     * 마우스 버튼이 계속 눌린 drag/rotate/pan 상태면 interaction 상태를 유지하고,
     * 버튼이 없는 wheel zoom settle 상태에서만 transient flag를 해제한다.
     */
    void finishTransientCameraInteraction();
    [[nodiscard]] bool hasRenderableContent() const noexcept;
    void establishInitialCamera();
    void captureInitialCamera();

private:
    std::vector<vtkIdType> m_surfacePointIds;
    std::vector<std::size_t> m_surfaceValidIndices;
    std::vector<std::uint8_t> m_surfaceValidMask;
    int m_surfaceCacheWidth = 0;
    int m_surfaceCacheHeight = 0;
    bool m_surfaceCacheUsesExplicitCoordinates = false;
    bool m_surfaceCacheHasValidMask = false;
    bool m_pointInspectionEnabled = false;
    bool m_renderQueued = false;
    bool m_resizeInProgress = false;
    bool m_pointerInteractionActive = false;
    bool m_hasPickMarker = false;
    vtkIdType m_pickMarkerPointId = -1;
    ActiveActorKind m_pickMarkerActorKind = ActiveActorKind::None;
    std::array<double, 3> m_pickMarkerPosition{};
    ActiveActorKind m_activeActorKind = ActiveActorKind::None;
    CameraState m_initialCamera;

    QVBoxLayout* m_layout = nullptr;
    QVTKOpenGLNativeWidget* m_vtkWidget = nullptr;
    QTimer* m_resizeSettledTimer = nullptr;
    QTimer* m_interactionSettledTimer = nullptr;
    QString m_pickInfoText;

    vtkSmartPointer<vtkGenericOpenGLRenderWindow> m_renderWindow;
    vtkSmartPointer<vtkRenderer> m_renderer;
    vtkSmartPointer<vtkRenderer> m_pickMarkerRenderer;
    vtkSmartPointer<vtkPolyData> m_surfaceData;
    vtkSmartPointer<vtkPoints> m_surfacePoints;
    vtkSmartPointer<vtkCellArray> m_surfaceTriangles;
    vtkSmartPointer<vtkFloatArray> m_surfaceScalars;
    vtkSmartPointer<vtkPolyDataMapper> m_surfaceMapper;
    vtkSmartPointer<vtkActor> m_surfaceActor;
    vtkSmartPointer<vtkPolyData> m_pickMarkerData;
    vtkSmartPointer<vtkPoints> m_pickMarkerPoints;
    vtkSmartPointer<vtkCellArray> m_pickMarkerVerts;
    vtkSmartPointer<vtkPolyDataMapper> m_pickMarkerMapper;
    vtkSmartPointer<vtkActor> m_pickMarkerActor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
    vtkSmartPointer<vtkPointPicker> m_pointPicker;
    PointCloudRenderPath m_pointCloudPath;
};
