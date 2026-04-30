#pragma once

/**
 * @file GraphicsSceneTypes.h
 * @brief Defines the public scene contract and display option types for GraphicsEngine.
 *
 * Centralizes display modes, RangeFrame channels, image color views, and scene
 * payload structures shared by backends and UI.
 */

#include "graphics/data/GraphicsData.h"

#include <QImage>

#include <cstdint>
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
enum class RangeFrameChannel
{
    Range,
    Intensity,
    Confidence
};

enum class GraphicsSceneContent : std::uint8_t
{
    None = 0U,
    Image = 1U << 0U,
    RangeFrame = 1U << 1U,
    PointCloud = 1U << 2U,
    AuxiliaryImages = 1U << 3U,
    All = (1U << 0U) | (1U << 1U) | (1U << 2U) | (1U << 3U)
};

[[nodiscard]] constexpr GraphicsSceneContent operator|(const GraphicsSceneContent lhs,
                                                       const GraphicsSceneContent rhs) noexcept
{
    return static_cast<GraphicsSceneContent>(static_cast<std::uint8_t>(lhs) | static_cast<std::uint8_t>(rhs));
}

[[nodiscard]] constexpr GraphicsSceneContent operator&(const GraphicsSceneContent lhs,
                                                       const GraphicsSceneContent rhs) noexcept
{
    return static_cast<GraphicsSceneContent>(static_cast<std::uint8_t>(lhs) & static_cast<std::uint8_t>(rhs));
}

[[nodiscard]] constexpr bool hasSceneContent(const GraphicsSceneContent content,
                                             const GraphicsSceneContent flag) noexcept
{
    return (content & flag) != GraphicsSceneContent::None;
}

enum class ColorLayerModel
{
    Source,
    RGB,
    CMYK,
    HSL,
    HSV,
    YUV,
    Grayscale,
    Alpha,
    Mono
};

struct ImageColorView
{
    ColorLayerModel model = ColorLayerModel::Source;
    quint8 mask = 0;
    quint8 monoSourceBits = 16;
    quint8 monoWindowBits = 8;
    quint8 monoShift = 0;
};

/**
 * @brief GraphicsEngine에 멀티모달 입력을 한 번에 전달하기 위한 상위 컨테이너다.
 *
 * @details
 * 하나의 frame에 image, range, point cloud, auxiliary image를 같이 포함할 수 있다.
 * blaze나 stereo처럼 여러 modality를 함께 전달하는 센서에서 사용한다.
 */
struct GraphicsScenePayload
{
    GraphicsSceneContent content = GraphicsSceneContent::All;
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
    bool fitOnUpdate = false;
};
