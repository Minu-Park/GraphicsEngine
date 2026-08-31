#pragma once

/**
 * @file GraphicsSceneTypes.h
 * @brief Defines the public scene contract and display option types for GraphicsEngine.
 *
 * Centralizes display modes, RangeFrame channels, image color views, and scene
 * structures shared by backends and UI.
 */

#include "GraphicsImage.h"
#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QImage>

#include <cstdint>
#include <optional>
#include <string>

/**
 * @brief GraphicsEngine이 처리하는 기본 표시 모드를 정의한다.
 *
 * @details
 * 2D/3D backend routing과 statusbar mode selection이 공유하는 표시 모드다.
 */
enum class GraphicsDisplayMode
{
    Image2D,
    Range2D,
    Surface3D,
    PointCloud3D
};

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

enum class GraphicsScene3DContent : std::uint8_t
{
    None = 0U,
    RangeFrame = 1U << 0U,
    PointCloud = 1U << 1U,
    SurfaceMesh = 1U << 2U,
    ColorImage = 1U << 3U,
    All = (1U << 0U) | (1U << 1U) | (1U << 2U) | (1U << 3U)
};

/**
 * @brief Defines whether a GraphicsScene3D replaces the scene or patches it.
 *
 * Snapshot is the default so existing adapters cannot accidentally retain a
 * resource that was not produced for the current frame. Patch is opt-in and
 * requires explicit Set/Keep/Clear semantics through content and clearContent.
 */
enum class GraphicsScene3DUpdateMode : std::uint8_t
{
    Snapshot,
    Patch
};

[[nodiscard]] constexpr GraphicsScene3DContent operator|(const GraphicsScene3DContent lhs,
                                                         const GraphicsScene3DContent rhs) noexcept
{
    return static_cast<GraphicsScene3DContent>(static_cast<std::uint8_t>(lhs) | static_cast<std::uint8_t>(rhs));
}

[[nodiscard]] constexpr GraphicsScene3DContent operator&(const GraphicsScene3DContent lhs,
                                                         const GraphicsScene3DContent rhs) noexcept
{
    return static_cast<GraphicsScene3DContent>(static_cast<std::uint8_t>(lhs) & static_cast<std::uint8_t>(rhs));
}

[[nodiscard]] constexpr bool hasScene3DContent(const GraphicsScene3DContent content,
                                               const GraphicsScene3DContent flag) noexcept
{
    return (content & flag) != GraphicsScene3DContent::None;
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

enum class GraphicsImageRegistration : std::uint8_t
{
    Unspecified,
    Unregistered,
    RegisteredToRange,
    RangeRegisteredToImage
};

struct GraphicsScene3DMeta
{
    std::string sourceName;
    std::string cohortId;
    std::string frameId;
    std::uint64_t frameIndex = 0;
    bool retainSurfaceMesh = false;
    GraphicsImageRegistration colorRegistration = GraphicsImageRegistration::Unspecified;
    /** Display mode restored when this snapshot is loaded from PG3D. */
    std::optional<GraphicsDisplayMode> savedDisplayMode;
    /** Payloads generated from another saved resource during export. */
    GraphicsScene3DContent derivedContent = GraphicsScene3DContent::None;
};

struct GraphicsSceneState
{
    std::optional<QImage> image;
    std::optional<GraphicsImage> nativeImage;
    GraphicsImageRegistration imageRegistration = GraphicsImageRegistration::Unspecified;
    std::optional<RangeFrame> rangeFrame;
    std::optional<GraphicsScene3DMeta> sceneMeta;
};

struct GraphicsScene3DRequest
{
    GraphicsScene3DContent content = GraphicsScene3DContent::All;
    bool includeRangeAuxiliaryChannels = true;
    bool includePointCloudColors = true;
    bool retainSurfaceMesh = false;
};

/**
 * @brief sensor-neutral 3D scene 입력 컨테이너다.
 *
 * @details
 * adapter는 raw SDK 데이터를 이 구조로 변환하고, engine은 현재 display mode에 필요한
 * resource 하나만 backend에 적용한다.
 */
struct GraphicsScene3D
{
    GraphicsScene3DUpdateMode updateMode = GraphicsScene3DUpdateMode::Snapshot;
    // Snapshot ignores this mask and replaces all resources. Patch treats it
    // as the explicit Set mask, so None is the safe default for Keep.
    GraphicsScene3DContent content = GraphicsScene3DContent::None;
    /** In Patch mode, resources in neither mask are retained. */
    GraphicsScene3DContent clearContent = GraphicsScene3DContent::None;
    std::optional<QImage> colorImage;
    std::optional<RangeFrame> rangeFrame;
    std::optional<PointCloudData> pointCloud;
    std::optional<SurfaceMeshData> surfaceMesh;
    GraphicsScene3DMeta meta;
    std::optional<InitialView3D> surfaceInitialView;
    std::optional<InitialView3D> pointCloudInitialView;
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
