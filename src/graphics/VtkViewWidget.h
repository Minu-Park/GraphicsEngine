#pragma once

/**
 * @file VtkViewWidget.h
 * @brief VTK widget for 3D surface, point cloud, and geometry rendering.
 *
 * Handles RangeFrame surface meshes, PointCloudData, external vtkPolyData, and
 * 3D point inspection. It does not include a 2D image/sequence display path.
 */

#include "GraphicsData.h"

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
class vtkUnsignedCharArray;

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
    void rebuildSurfacePipeline();
    void rebuildPointCloudPipeline(const PointCloudData& cloud);
    void applyPointCloudData(const PointCloudData& cloud);
    void invalidateSurfaceCache();

    /**
     * @brief 현재 데이터 종류에 맞춰 actor와 pick list를 정리한다.
     */
    void applyActiveActor();
    void updateHoverInfo(const QPoint& widgetPosition);
    void scheduleRender(bool allowEmpty = false);
    void beginInteractiveResize();
    [[nodiscard]] bool hasRenderableContent() const noexcept;
    void establishInitialCamera();
    void captureInitialCamera();

    /**
     * @brief 프레임 전체의 유효한 Z 범위를 계산한다.
     *
     * @param minValue
     * 계산된 최소값이 저장될 출력 인자다.
     *
     * @param maxValue
     * 계산된 최대값이 저장될 출력 인자다.
     *
     * @return
     * 유효한 Z 값이 하나 이상 있으면 true를 반환한다.
     */
    bool computeScalarRange(double& minValue, double& maxValue, bool useWorldZ = false) const;

private:
    RangeFrame m_frame;
    PointCloudData m_pointCloud;
    std::vector<vtkIdType> m_surfacePointIds;
    std::vector<std::uint8_t> m_surfaceValidMask;
    int m_surfaceCacheWidth = 0;
    int m_surfaceCacheHeight = 0;
    bool m_surfaceCacheHasValidMask = false;
    bool m_pointInspectionEnabled = true;
    bool m_renderQueued = false;
    bool m_resizeInProgress = false;
    ActiveActorKind m_activeActorKind = ActiveActorKind::None;
    CameraState m_initialCamera;

    QVBoxLayout* m_layout = nullptr;
    QVTKOpenGLNativeWidget* m_vtkWidget = nullptr;
    QTimer* m_resizeSettledTimer = nullptr;

    vtkSmartPointer<vtkGenericOpenGLRenderWindow> m_renderWindow;
    vtkSmartPointer<vtkRenderer> m_renderer;
    vtkSmartPointer<vtkPolyData> m_surfaceData;
    vtkSmartPointer<vtkPolyData> m_pointCloudData;
    vtkSmartPointer<vtkPoints> m_surfacePoints;
    vtkSmartPointer<vtkCellArray> m_surfaceTriangles;
    vtkSmartPointer<vtkFloatArray> m_surfaceScalars;
    vtkSmartPointer<vtkPoints> m_pointCloudPoints;
    vtkSmartPointer<vtkCellArray> m_pointCloudVertices;
    vtkSmartPointer<vtkUnsignedCharArray> m_pointCloudColors;
    vtkSmartPointer<vtkPolyDataMapper> m_surfaceMapper;
    vtkSmartPointer<vtkPolyDataMapper> m_pointCloudMapper;
    vtkSmartPointer<vtkActor> m_surfaceActor;
    vtkSmartPointer<vtkActor> m_pointCloudActor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
    vtkSmartPointer<vtkPointPicker> m_pointPicker;
};
