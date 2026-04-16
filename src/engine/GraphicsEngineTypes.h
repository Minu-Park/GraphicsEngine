#pragma once

#include "graphics/GraphicsData.h"

#include <QImage>

#include <optional>
#include <vector>

/**
 * @brief GraphicsEngine이 처리하는 기본 표시 모드를 정의한다.
 *
 * @details
 * 초기 구현은 2D 이미지 표시 성능을 우선하므로 Image2D와 Range2D를 먼저 사용한다.
 * Surface3D와 PointCloud3D는 이후 VTK backend를 연결할 때 같은 enum을 그대로 확장한다.
 */
enum class GraphicsDisplayMode
{
    Image2D,
    Range2D,
    Surface3D,
    PointCloud3D
};

/**
 * @brief RangeFrame에서 어떤 채널을 2D/3D 표시의 기준값으로 사용할지 정의한다.
 *
 * @details
 * range는 높이/깊이 값, intensity는 광량 또는 reflectance, confidence는 품질 정보를 의미한다.
 */
enum class GraphicsChannel
{
    Range,
    Intensity,
    Confidence
};

/**
 * @brief 향후 3D backend와 분석 계층이 공유할 포인트클라우드 입력 구조다.
 *
 * @details
 * 현재 단계에서는 시그니처만 먼저 고정한다.
 * public API가 특정 PCL 타입에 직접 의존하지 않도록 가벼운 engine 내부 구조로 둔다.
 */
struct PointCloudData
{
    std::vector<float> xyz;
    std::vector<std::uint8_t> rgb;
    std::vector<float> intensity;
    std::vector<std::uint8_t> validMask;
};

/**
 * @brief GraphicsEngine에 멀티모달 입력을 한 번에 전달하기 위한 상위 컨테이너다.
 *
 * @details
 * 하나의 frame에 image, range, point cloud, auxiliary image를 같이 포함할 수 있다.
 * blaze나 stereo처럼 여러 modality를 함께 전달하는 센서에서 사용한다.
 */
struct GraphicsSceneData
{
    std::optional<QImage> image;
    std::optional<RangeFrame> rangeFrame;
    std::optional<PointCloudData> pointCloud;
    std::optional<QImage> intensityImage;
    std::optional<QImage> confidenceImage;
};

/**
 * @brief 화면 표시 관련 옵션을 정의한다.
 *
 * @details
 * 성능 우선 정책에 맞춰 expensive 후처리는 기본적으로 모두 끈 상태로 시작한다.
 */
struct GraphicsDisplayOptions
{
    bool fitOnUpdate = true;
    bool showCrosshair = false;
    bool showHistogram = false;
    bool showLineProfile = false;
    bool preferPerformanceOverQuality = true;
};
