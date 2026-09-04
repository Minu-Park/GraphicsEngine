#pragma once

/**
 * @file GraphicsSceneTypes.h
 * @brief Defines the public scene contract and display option types for GraphicsEngine.
 *
 * Centralizes display modes, RangeFrame channels, image color views, and scene
 * structures shared by backends and UI.
 */

#include "GraphicsFrame.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <cstdint>
#include <optional>
#include <string>

enum class GraphicsDisplayMode
{
    Image2D,
    Range2D,
    Surface3D,
    PointCloud3D
};

/**
 * @brief GraphicsEngine이 처리하는 기본 표시 모드를 정의한다.
 *
 * @details
 * 2D/3D backend routing과 statusbar mode selection이 공유하는 표시 모드다.
 */
enum class GraphicsSourceLayout
{
    /** Show every displayable source simultaneously. */
    Grid,
    /** Show one source selected by a tab bar. */
    Tabs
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
    std::uint8_t mask = 0;
    std::uint8_t monoSourceBits = 16;
    std::uint8_t monoWindowBits = 8;
    std::uint8_t monoShift = 0;
};

struct GraphicsSceneState
{
    std::optional<GraphicsImage> nativeImage;
    std::optional<RangeFrame> rangeFrame;
    std::optional<GraphicsFrameMetadata> frameMetadata;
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
    /** Unit used by Range2D hover and analysis value presentation. */
    GraphicsLengthDisplayUnit lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    /** Shared color source for Range2D, Surface3D, and PointCloud3D. */
    GraphicsColorOptions colorOptions;
    enum class RainbowRangeMode
    {
        Automatic,
        Manual
    };

    RainbowRangeMode rainbowRangeMode = RainbowRangeMode::Automatic;
    bool rainbowRangeFirstFrame = false;
    RainbowRangeSet rainbowManualRanges;
};
