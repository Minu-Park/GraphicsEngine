#pragma once

/**
 * @file GraphicsSceneTypes.h
 * @brief Defines the public scene contract and display option types for GraphicsEngine.
 *
 * Centralizes display modes, RangeFrame channels, image color views, and scene
 * structures shared by backends and UI.
 */

#include "GraphicsFrame.h"
#include "GraphicsImageScalar.h"
#include "GraphicsPresentationConfig.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/data/GraphicsViewportState.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

/**
 * @brief Display modes of the engine.
 *
 * @details Shared by 2D/3D backend routing and the status-bar mode selector.
 */
enum class GraphicsDisplayMode
{
    Image2D,
    Range2D,
    Surface3D,
    PointCloud3D
};

/**
 * @brief Arrangement of multiple 2D sources in the image view.
 */
enum class GraphicsSourceLayout
{
    /** Show every displayable source simultaneously. */
    Grid,
    /** Show one source selected by a tab bar. */
    Tabs
};

/** @brief Validates the declared source arrangements shared by GUI and consumer commands. */
[[nodiscard]] inline bool graphicsSourceLayoutIsValid(GraphicsSourceLayout layout) noexcept
{
    return layout == GraphicsSourceLayout::Grid || layout == GraphicsSourceLayout::Tabs;
}


/**
 * @brief RangeFrame field shown by the 2D range view and used as its value source.
 *
 * @details Range is the height or depth value, Intensity the measured light or
 *          reflectance, and Confidence the producer's per-sample quality value.
 */
enum class RangeFrameChannel
{
    Range,
    Intensity,
    Confidence
};

[[nodiscard]] inline bool rangeFrameHasChannel(
    const RangeFrame& frame,
    const RangeFrameChannel channel) noexcept
{
    switch (channel)
    {
    case RangeFrameChannel::Range:
        return frame.isValid();
    case RangeFrameChannel::Intensity:
        return frame.isValid() && !frame.intensity.empty();
    case RangeFrameChannel::Confidence:
        return frame.isValid() && !frame.confidence.empty();
    }
    return false;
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
    std::uint8_t mask = 0;
    std::uint8_t monoSourceBits = 16;
    std::uint8_t monoWindowBits = 8;
    std::uint8_t monoShift = 0;
    /** Finite scalar window; it never changes source samples. */
    bool scalarAutoRange = true;
    double scalarMinimum = 0.0;
    double scalarMaximum = 1.0;
};

/** @brief Reports declared image color models without depending on enum ordinals. */
[[nodiscard]] inline bool graphicsColorLayerModelIsValid(ColorLayerModel model) noexcept
{
    switch (model) {
    case ColorLayerModel::Source: case ColorLayerModel::RGB: case ColorLayerModel::CMYK:
    case ColorLayerModel::HSL: case ColorLayerModel::HSV: case ColorLayerModel::YUV:
    case ColorLayerModel::Grayscale: case ColorLayerModel::Alpha: case ColorLayerModel::Mono: return true;
    }
    return false;
}

/** @brief Validates a channel/Mono change against the active source's declared color controls. */
[[nodiscard]] inline bool graphicsImageColorViewIsValidFor(const ImageColorView& requested, const ImageColorView& current) noexcept
{
    if (!graphicsColorLayerModelIsValid(requested.model) || requested.model != current.model) return false;
    if (requested.model == ColorLayerModel::Mono)
        return requested.mask == current.mask && requested.monoSourceBits == current.monoSourceBits
            && requested.monoWindowBits >= 1 && requested.monoWindowBits <= std::min<unsigned>(8, current.monoSourceBits)
            && requested.monoShift <= current.monoSourceBits - requested.monoWindowBits;
    const unsigned allowed = requested.model == ColorLayerModel::CMYK ? 15 :
        (requested.model == ColorLayerModel::Grayscale || requested.model == ColorLayerModel::Alpha ? 1 : 7);
    return requested.mask && !(requested.mask & ~allowed) && requested.monoSourceBits == current.monoSourceBits
        && requested.monoWindowBits == current.monoWindowBits && requested.monoShift == current.monoShift;
}


/** @brief Transient active-resource references derived from the accepted frame. */
struct GraphicsFrameView
{
    std::optional<GraphicsImage> nativeImage;
    /** Aliases the active range resource inside the engine's current frame; never a copy. */
    std::shared_ptr<const RangeFrame> rangeFrame;


    [[nodiscard]] bool hasValidImage() const noexcept
    {
        return nativeImage.has_value() && nativeImage->isValid();
    }

    [[nodiscard]] bool hasValidRangeFrame() const noexcept
    {
        return rangeFrame != nullptr && rangeFrame->isValid();
    }

    /** @brief Offers a pixel-grid surface without changing the image resource kind. */
    [[nodiscard]] bool canDeriveImageSurface() const noexcept
    {
        return nativeImage.has_value() && graphicsImageCanFormSurface(*nativeImage);
    }

    [[nodiscard]] bool canDeriveSurface() const noexcept
    {
        return rangeFrame != nullptr && rangeFrame->canDeriveSurface();
    }

    [[nodiscard]] bool canDerivePointCloud() const noexcept
    {
        return rangeFrame != nullptr && rangeFrame->canDerivePointCloud();
    }

    [[nodiscard]] bool hasRangeChannel(const RangeFrameChannel channel) const noexcept
    {
        return hasValidRangeFrame() && rangeFrameHasChannel(*rangeFrame, channel);
    }
};

/**
 * @brief View options shared by the 2D and 3D displays.
 *
 * @details Expensive post-processing starts disabled, in line with the
 *          performance-first display policy.
 */
struct GraphicsDisplayOptions
{
    /** Editor envelope only; canonical scalar windows accept any finite increasing endpoints. */
    static constexpr double kMinimumScalarEditorValue = -1.0e38;
    static constexpr double kMaximumScalarEditorValue = 1.0e38;
    bool fitOnUpdate = false;
    /** Pace 2D payload application to the monitor refresh rate; disabling does not change ingress or vsync. */
    bool limitToMonitorRefresh = true;
    /** Display window for 32-bit integer and floating monochrome images. */
    bool imageScalarAutoRange = true;
    double imageScalarMinimum = 0.0;
    double imageScalarMaximum = 1.0;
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
    /** Bounded ingress policy and capacity for the unified setFrame() path. */
    GraphicsPresentationConfig presentation;
};

/** @brief Returns the first invalid public display field, or null for valid settings. */
[[nodiscard]] inline const char* graphicsDisplayOptionsInvalidField(const GraphicsDisplayOptions& options) noexcept
{
    if (!std::isfinite(options.imageScalarMinimum)) return "imageScalarMinimum";
    if (!std::isfinite(options.imageScalarMaximum)
        || (!options.imageScalarAutoRange && options.imageScalarMinimum >= options.imageScalarMaximum)) return "imageScalarMaximum";
    const auto unit = options.lengthDisplayUnit;
    if (unit != GraphicsLengthDisplayUnit::Automatic && unit != GraphicsLengthDisplayUnit::Millimeter
        && unit != GraphicsLengthDisplayUnit::Micrometer && unit != GraphicsLengthDisplayUnit::Nanometer) return "lengthUnit";
    const auto color = options.colorOptions.colorMode;
    if (color != ColorMode::Automatic && color != ColorMode::Original && color != ColorMode::Rainbow) return "colorMode";
    const auto source = options.colorOptions.scalarSource;
    if (source != ScalarFieldSource::Height && source != ScalarFieldSource::Scalar
        && source != ScalarFieldSource::Intensity && source != ScalarFieldSource::Confidence) return "scalarSource";
    if (options.rainbowRangeMode != GraphicsDisplayOptions::RainbowRangeMode::Automatic
        && options.rainbowRangeMode != GraphicsDisplayOptions::RainbowRangeMode::Manual) return "rainbowMode";
    const auto& ranges = options.rainbowManualRanges;
    if (!graphicsRainbowBoundIsValid(ranges.height.minimum)) return "rainbowRanges.height.minimum";
    if (!graphicsRainbowBoundIsValid(ranges.height.maximum)) return "rainbowRanges.height.maximum";
    if (!graphicsRainbowBoundIsValid(ranges.scalar.minimum)) return "rainbowRanges.scalar.minimum";
    if (!graphicsRainbowBoundIsValid(ranges.scalar.maximum)) return "rainbowRanges.scalar.maximum";
    if (!graphicsRainbowBoundIsValid(ranges.intensity.minimum)) return "rainbowRanges.intensity.minimum";
    if (!graphicsRainbowBoundIsValid(ranges.intensity.maximum)) return "rainbowRanges.intensity.maximum";
    if (!graphicsRainbowBoundIsValid(ranges.confidence.minimum)) return "rainbowRanges.confidence.minimum";
    if (!graphicsRainbowBoundIsValid(ranges.confidence.maximum)) return "rainbowRanges.confidence.maximum";
    if (!options.presentation.isValid()) return "presentation";
    return nullptr;
}

/** @brief Validates display settings through the field-diagnostic authority. */
[[nodiscard]] inline bool graphicsDisplayOptionsAreValid(const GraphicsDisplayOptions& options) noexcept
{
    return graphicsDisplayOptionsInvalidField(options) == nullptr;
}

/** Existing optional adaptive refresh cap; zero leaves cadence adaptive. */
namespace GraphicsLiveAnalysisLimits
{
inline constexpr int kMinimumHz = 0;
inline constexpr int kMaximumHz = 1000;
}

/** @brief Compares display configuration independently of source/frame state. */
[[nodiscard]] inline bool operator==(const GraphicsDisplayOptions& a, const GraphicsDisplayOptions& b) noexcept
{
    return a.fitOnUpdate == b.fitOnUpdate && a.limitToMonitorRefresh == b.limitToMonitorRefresh
        && a.imageScalarAutoRange == b.imageScalarAutoRange && a.imageScalarMinimum == b.imageScalarMinimum
        && a.imageScalarMaximum == b.imageScalarMaximum && a.lengthDisplayUnit == b.lengthDisplayUnit
        && a.colorOptions.colorMode == b.colorOptions.colorMode && a.colorOptions.scalarSource == b.colorOptions.scalarSource
        && a.rainbowRangeMode == b.rainbowRangeMode && a.rainbowRangeFirstFrame == b.rainbowRangeFirstFrame
        && a.rainbowManualRanges == b.rainbowManualRanges && a.presentation == b.presentation;
}

/** @brief Identifies one populated 2D page exposed by the current image/range filter. */
struct Graphics2DPageState
{
    std::string id;
    std::string title;
    bool range = false;
};

/** @brief Copies selected view state and scene-derived availability without retaining payloads.
 * @note The 2D source is independent of the active 3D resource; zoom is absent outside a populated 2D mode.
 */
struct GraphicsViewState
{
    GraphicsDisplayMode mode = GraphicsDisplayMode::Image2D;
    std::optional<GraphicsDisplayMode> preferredMode;
    std::vector<GraphicsDisplayMode> availableModes;
    RangeFrameChannel rangeChannel = RangeFrameChannel::Range;
    std::vector<RangeFrameChannel> availableRangeChannels;
    std::string activeResourceId;
    std::string active2DSourceId;
    GraphicsSourceLayout sourceLayout = GraphicsSourceLayout::Grid;
    std::optional<double> zoomPercent;
    std::vector<Graphics2DPageState> pages;
    bool sourceLayoutAvailable = false;
    GraphicsDisplayOptions displayOptions;
    SurfaceRenderOptions surfaceOptions;
    PointCloudRenderOptions pointCloudOptions;
    /** @brief Active populated Image2D page's actual color view; absent for other modes or no data. */
    std::optional<ImageColorView> imageColorView;
    bool imageColorControlsAvailable = false;
    std::optional<Graphics2DViewportState> viewport2D;
    std::optional<GraphicsCameraState> camera3D;
};
