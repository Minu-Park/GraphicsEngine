#pragma once

#include "GraphicsEngineTypes.h"

#include <QWidget>

class QStackedLayout;
class ImageViewBackend;
class VtkViewBackend;

/**
 * @brief 멀티모달 2D/3D 시각화를 담당하는 상위 엔진 위젯이다.
 *
 * @details
 * 현재 1차 구현은 2D 성능 경로를 우선하며, MQIT 기반 2D backend를 먼저 연결한다.
 * 이후 3D VTK backend를 같은 상위 API 뒤에 연결해도 public 시그니처를 유지하는 것이 목적이다.
 */
class GraphicsEngine final : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief GraphicsEngine 인스턴스를 생성하고 기본 2D backend를 구성한다.
     *
     * @param parent
     * Qt 부모 위젯이다. null이면 독립 위젯으로 생성된다.
     */
    explicit GraphicsEngine(QWidget* parent = nullptr);
    void loadFile(const QString& filePath);

    /**
     * @brief 단일 2D 이미지를 바로 표시한다.
     *
     * @param image
     * 즉시 표시할 입력 이미지다. null image가 들어오면 현재 장면을 비운다.
     */
    void setImage(const QImage& image);

    /**
     * @brief organized range 데이터를 받아 현재 채널 기준 2D 이미지로 변환해 표시한다.
     *
     * @param frame
     * 센서 공통 내부 포맷으로 정규화된 range frame이다.
     */
    void setRangeFrame(const RangeFrame& frame);

    /**
     * @brief point cloud 데이터를 받아 이후 3D backend가 사용할 현재 scene 상태를 갱신한다.
     *
     * @param cloud
     * engine 내부 공통 point cloud 구조다.
     */
    void setPointCloud(const PointCloudData& cloud);

    /**
     * @brief 멀티모달 scene 데이터를 한 번에 전달한다.
     *
     * @param sceneData
     * image, range, point cloud를 선택적으로 포함하는 상위 입력 컨테이너다.
     */
    void setSceneData(const GraphicsSceneData& sceneData);

    /**
     * @brief 현재 표시 모드를 변경한다.
     *
     * @param mode
     * GraphicsDisplayMode enum 값이다.
     */
    void setDisplayMode(GraphicsDisplayMode mode);

    /**
     * @brief RangeFrame에서 어떤 채널을 표시할지 변경한다.
     *
     * @param channel
     * Range, Intensity, Confidence 중 하나다.
     */
    void setActiveChannel(GraphicsChannel channel);

    /**
     * @brief 표시 옵션을 변경한다.
     *
     * @param options
     * fit, crosshair, histogram 등 화면 표시 옵션 집합이다.
     */
    void setDisplayOptions(const GraphicsDisplayOptions& options);

    /**
     * @brief 현재 장면 데이터를 모두 제거한다.
     */
    void clearData();

    /**
     * @brief 현재 활성 backend의 카메라 또는 뷰 상태를 초기화한다.
     */
    void resetView();

    /**
     * @brief 현재 표시 모드를 반환한다.
     *
     * @return
     * GraphicsEngine의 활성 표시 모드다.
     */
    [[nodiscard]] GraphicsDisplayMode displayMode() const noexcept;

    /**
     * @brief 현재 활성 채널을 반환한다.
     *
     * @return
     * RangeFrame 표시 시 사용하는 채널이다.
     */
    [[nodiscard]] GraphicsChannel activeChannel() const noexcept;

private:
    /**
     * @brief UI palette와 background를 성능 우선 2D 뷰에 맞게 흰색으로 고정한다.
     *
     * @details
     * 시스템 다크모드 여부와 무관하게 2D 작업 화면은 흰색 배경을 유지한다.
     */
    void applyLightSurfacePolicy();

    /**
     * @brief 현재 scene data와 display mode 조합에 맞는 backend 화면을 갱신한다.
     */
    void refreshVisibleBackend();

private:
    GraphicsSceneData m_sceneData;
    GraphicsDisplayMode m_displayMode = GraphicsDisplayMode::Image2D;
    GraphicsChannel m_activeChannel = GraphicsChannel::Range;
    GraphicsDisplayOptions m_displayOptions;

    QStackedLayout* m_stackedLayout = nullptr;
    ImageViewBackend* m_imageBackend = nullptr;
    VtkViewBackend* m_vtkBackend = nullptr;
};
