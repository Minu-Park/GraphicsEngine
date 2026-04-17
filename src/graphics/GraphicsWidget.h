#pragma once

#include "GraphicsData.h"
#include "GraphicsViewMode.h"

#include <QTimer>
#include <QWidget>

#include <optional>
#include <vector>

#include <vtkNew.h>
#include <vtkSmartPointer.h>

class QVBoxLayout;
class QVTKOpenGLNativeWidget;
class vtkActor;
class vtkCamera;
class vtkGenericOpenGLRenderWindow;
class vtkImageActor;
class vtkImageData;
class vtkLookupTable;
class vtkPointPicker;
class vtkPolyData;
class vtkPolyDataMapper;
class vtkRenderer;
class vtkUnsignedCharArray;

/**
 * @brief 범용 range 데이터를 2D/3D로 표시하는 재사용 가능한 Qt 위젯이다.
 *
 * @details
 * GraphicsWidget은 내부에 VTK render window를 보유한 QWidget이며,
 * QMainWindow, QDockWidget, custom panel 등 어느 Qt 컨테이너에도 붙일 수 있도록 설계한다.
 * 현재 단계에서는 최소 뼈대에 집중하고, 이후 센서별 adapter와 전처리 파이프라인을 연결한다.
 */
class GraphicsWidget final : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief GraphicsWidget 인스턴스를 생성하고 VTK 렌더링 객체를 초기화한다.
     *
     * @param parent
     * Qt 부모 위젯이다. null이면 독립 위젯으로 생성된다.
     */
    explicit GraphicsWidget(QWidget* parent = nullptr);

    /**
     * @brief 현재 표시 중인 데이터를 제거하고 빈 장면으로 되돌린다.
     *
     * @details
     * 센서 연결 해제나 새 데이터셋 로딩 전 초기화에 사용한다.
     */
    void clearFrame();

    /**
     * @brief 공통 RangeFrame 데이터를 받아 현재 모드에 맞는 2D/3D 표현을 갱신한다.
     *
     * @param frame
     * 센서 어댑터가 정규화한 입력 프레임이다. width, height, zValues의 일관성이 맞아야 한다.
     */
    void setFrame(const RangeFrame& frame);
    void setPointCloud(const PointCloudData& cloud);

    /**
     * @brief 외부 polydata를 현재 3D actor에 직접 연결한다.
     *
     * @param polyData
     * 파일 로더나 다른 backend가 생성한 vtkPolyData다.
     */
    void setPolyData(vtkSmartPointer<vtkPolyData> polyData);

    /**
     * @brief 표시 모드를 2D 또는 3D로 전환한다.
     *
     * @param mode
     * GraphicsViewMode::TwoD 또는 GraphicsViewMode::ThreeD 중 하나다.
     */
    void setViewMode(GraphicsViewMode mode);

    /**
     * @brief 현재 카메라를 표시 대상에 맞춰 다시 정렬한다.
     *
     * @details
     * 새 프레임이 들어온 직후나, 사용자가 원래 시점으로 되돌아가고 싶을 때 호출한다.
     */
    void resetCamera();

    /**
     * @brief 2D 표시 성능 최적화를 위한 빠른 경로 사용 여부를 기록한다.
     *
     * @param enabled
     * true면 2D 전용 경량 파이프라인 도입을 위한 의도를 활성화한다.
     * 현재는 구조만 보유하며, 이후 vtkImageSlice 기반 최적화로 확장할 수 있다.
     */
    void setPreferFast2D(bool enabled);
    void setPointInspectionEnabled(bool enabled);
    [[nodiscard]] bool isPointInspectionEnabled() const noexcept;

    /**
     * @brief 현재 표시 모드를 반환한다.
     *
     * @return
     * GraphicsWidget이 현재 사용 중인 표시 모드다.
     */
    [[nodiscard]] GraphicsViewMode viewMode() const noexcept;

signals:
    /**
     * @brief 현재 마우스 위치에서 pick된 3D 정보 문자열을 전달한다.
     *
     * @param text
     * point id, 좌표, scalar 등을 포함한 사람이 읽을 수 있는 요약 문자열이다.
     */
    void hoverInfoChanged(const QString& text);

private:
    /**
     * @brief Qt 레이아웃과 VTK render window 연결을 구성한다.
     *
     * @details
     * 위젯 생성 시 한 번만 호출되며, QWidget 내부에 QVTKOpenGLNativeWidget을 배치한다.
     */
    void initializeWidget();

    /**
     * @brief 2D용 vtkImageData를 현재 RangeFrame 기준으로 다시 생성한다.
     *
     * @details
     * validMask를 반영해 invalid 값을 0으로 채우고, 이후 lookup table을 통해 화면 색상으로 표시한다.
     */
    void rebuildImagePipeline();

    /**
     * @brief 3D용 surface polydata를 현재 RangeFrame 기준으로 다시 생성한다.
     *
     * @details
     * 정규 격자 데이터를 삼각형 표면으로 바꾸며, invalid 셀이 포함된 영역은 가능한 한 연결을 피한다.
     */
    void rebuildSurfacePipeline();

    /**
     * @brief 현재 view mode에 맞춰 actor 가시성과 카메라 투영을 정리한다.
     */
    void applyViewMode();
    void updateHoverInfo(const QPoint& widgetPosition);
    void scheduleRender(bool allowEmpty = false);
    void beginInteractiveResize();
    [[nodiscard]] bool hasRenderableContent() const noexcept;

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
    GraphicsViewMode m_viewMode = GraphicsViewMode::ThreeD;
    bool m_preferFast2D = true;
    bool m_pointInspectionEnabled = true;
    bool m_renderQueued = false;
    bool m_resizeInProgress = false;

    QVBoxLayout* m_layout = nullptr;
    QVTKOpenGLNativeWidget* m_vtkWidget = nullptr;
    QTimer* m_resizeSettledTimer = nullptr;

    vtkSmartPointer<vtkGenericOpenGLRenderWindow> m_renderWindow;
    vtkSmartPointer<vtkRenderer> m_renderer;
    vtkSmartPointer<vtkImageData> m_imageData;
    vtkSmartPointer<vtkImageActor> m_imageActor;
    vtkSmartPointer<vtkPolyData> m_surfaceData;
    vtkSmartPointer<vtkPolyData> m_pointCloudData;
    vtkSmartPointer<vtkPolyDataMapper> m_surfaceMapper;
    vtkSmartPointer<vtkPolyDataMapper> m_pointCloudMapper;
    vtkSmartPointer<vtkActor> m_surfaceActor;
    vtkSmartPointer<vtkActor> m_pointCloudActor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
    vtkSmartPointer<vtkPointPicker> m_pointPicker;
};
