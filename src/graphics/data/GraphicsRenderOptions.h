#pragma once

#include "graphics/data/GraphicsRainbowRange.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>

/**
 * @brief Selects whether color comes from the original RGB payload or a scalar
 * field mapped through the shared Rainbow ramp.
 */
enum class ColorMode
{
    Automatic,
    Original,
    Rainbow
};

/**
 * @brief The source selected after the availability/fallback policy is resolved.
 */
enum class ResolvedColorSource
{
    Unavailable,
    Rgb,
    Scalar,
    Height
};

enum class ScalarFieldSource
{
    Height,
    Scalar, // The field that ScalarFieldChoice::scalarField names.
    Intensity,
    Confidence
};

/** @brief Which measured field the Rainbow colors show. */
struct ScalarFieldChoice
{
    ScalarFieldSource scalarSource = ScalarFieldSource::Height;
    /**
     * Name of the scalar field, only for `ScalarFieldSource::Scalar`. Without a name a Range in 2D shows its selected
     * channel, and points in 3D show their first field.
     */
    std::string scalarField;
};

[[nodiscard]] inline bool operator==(const ScalarFieldChoice& a, const ScalarFieldChoice& b) noexcept
{
    return a.scalarSource == b.scalarSource
        && (a.scalarSource != ScalarFieldSource::Scalar || a.scalarField == b.scalarField);
}
[[nodiscard]] inline bool operator!=(const ScalarFieldChoice& a, const ScalarFieldChoice& b) noexcept { return !(a == b); }

enum class ScalarRangeMode
{
    FrameAuto,
    FirstFrame,
    Fixed
};

using SurfaceColorMode = ColorMode;
using SurfaceScalarRangeMode = ScalarRangeMode;
using RangeImageScalarRangeMode = ScalarRangeMode;

/**
 * @brief Color policy shared by Range2D, Surface3D, and PointCloud3D.
 *
 * Range policy and field availability are synchronized by GraphicsEngine;
 * this type contains only the user-facing source selection.
 */
struct GraphicsColorOptions : ScalarFieldChoice
{
    /** Normalized RGB components used by render appearance. */
    static constexpr double kMinimumRgbComponent = 0.0;
    static constexpr double kMaximumRgbComponent = 1.0;
    ColorMode colorMode = ColorMode::Automatic;
};

[[nodiscard]] inline bool operator==(const GraphicsColorOptions& a, const GraphicsColorOptions& b) noexcept
{
    return a.colorMode == b.colorMode && static_cast<const ScalarFieldChoice&>(a) == static_cast<const ScalarFieldChoice&>(b);
}

/**
 * @brief Render-path mirror of the shared color-selection policy.
 *
 * Rainbow is the only numeric color ramp. GraphicsDisplayOptions owns the
 * public source selection and GraphicsEngine synchronizes this mirror into
 * each render path together with the global range policy.
 */
struct ColorMappingSettings : GraphicsColorOptions
{
    ScalarRangeMode scalarRangeMode = ScalarRangeMode::FrameAuto;
    RainbowRangeSet rainbowRanges;
};

/** @brief Compares effective scalar/color policy without renderer state. */
[[nodiscard]] inline bool operator==(const ColorMappingSettings& a, const ColorMappingSettings& b) noexcept
{
    return static_cast<const GraphicsColorOptions&>(a) == static_cast<const GraphicsColorOptions&>(b)
        && a.scalarRangeMode == b.scalarRangeMode && a.rainbowRanges == b.rainbowRanges;
}

/** Limits of the values of a scalar field. 64-bit integers keep their exact limits beside the nearest doubles. */
struct ScalarRange
{
    bool hasRange = false;
    double minimum = 0.0;
    double maximum = 0.0;
    bool exactInteger = false;
    bool exactSigned = false;
    // Two's-complement bits for signed values, the unsigned value otherwise.
    std::uint64_t exactMinimum = 0U;
    std::uint64_t exactMaximum = 0U;

    [[nodiscard]] friend bool operator==(const ScalarRange& a, const ScalarRange& b) noexcept
    {
        return a.hasRange == b.hasRange && a.minimum == b.minimum && a.maximum == b.maximum
            && a.exactInteger == b.exactInteger && a.exactSigned == b.exactSigned
            && a.exactMinimum == b.exactMinimum && a.exactMaximum == b.exactMaximum;
    }
};

/** The range of the first frame for each quantity; the text is the name of a scalar field and empty for the others. */
using PinnedScalarRanges = std::map<std::pair<RainbowRangeKey, std::string>, ScalarRange>;

/** What decides the scalar colors of one 3D geometry. */
struct ScalarColors
{
    ColorMappingSettings settings;
    /** Empty unless the settings show the range of the first frame. */
    PinnedScalarRanges pinnedRanges;

    ScalarColors() = default;
    ScalarColors(ColorMappingSettings colors, PinnedScalarRanges pinned = {})
        : settings(std::move(colors)), pinnedRanges(std::move(pinned)) {}
};

inline constexpr std::array<double, 3> kInvalidDataColor{0.0, 0.0, 0.0};

[[nodiscard]] inline bool isColorModeAvailable(const ColorMappingSettings& settings,
                                                const bool hasRgb,
                                                const bool hasScalar,
                                                const bool hasHeight) noexcept
{
    switch (settings.colorMode)
    {
    case ColorMode::Automatic:
        return hasRgb || hasScalar || hasHeight;
    case ColorMode::Original:
        return hasRgb;
    case ColorMode::Rainbow:
        return settings.scalarSource == ScalarFieldSource::Height ? hasHeight : hasScalar;
    }

    return false;
}

/**
 * @brief Resolves a display source without retaining a stale source from a prior frame.
 *
 * Explicit Rainbow never falls back to RGB. When the selected scalar is
 * unavailable, Automatic chooses another available numeric field while
 * explicit Original/Rainbow choices resolve to the black invalid-data color.
 */
[[nodiscard]] inline ResolvedColorSource resolveColorSource(const ColorMappingSettings& settings,
                                                              const bool hasRgb,
                                                              const bool hasScalar,
                                                              const bool hasHeight) noexcept
{
    const auto resolveNumeric = [=]() noexcept
    {
        if (hasScalar)
        {
            return ResolvedColorSource::Scalar;
        }
        if (hasHeight)
        {
            return ResolvedColorSource::Height;
        }
        return ResolvedColorSource::Unavailable;
    };

    switch (settings.colorMode)
    {
    case ColorMode::Automatic:
        if (hasRgb)
        {
            return ResolvedColorSource::Rgb;
        }
        return resolveNumeric();

    case ColorMode::Original:
        if (hasRgb)
        {
            return ResolvedColorSource::Rgb;
        }
        break;

    case ColorMode::Rainbow:
        if (settings.scalarSource == ScalarFieldSource::Height)
        {
            if (hasHeight)
            {
                return ResolvedColorSource::Height;
            }
        }
        else if (hasScalar)
        {
            return ResolvedColorSource::Scalar;
        }
        break;
    }

    return ResolvedColorSource::Unavailable;
}

[[nodiscard]] inline RainbowRangeKey rainbowRangeKeyFor(
    const ScalarFieldSource source) noexcept
{
    switch (source)
    {
    case ScalarFieldSource::Height:
        return RainbowRangeKey::Height;
    case ScalarFieldSource::Scalar:
        return RainbowRangeKey::Scalar;
    case ScalarFieldSource::Intensity:
        return RainbowRangeKey::Intensity;
    case ScalarFieldSource::Confidence:
        return RainbowRangeKey::Confidence;
    }

    return RainbowRangeKey::Scalar;
}

[[nodiscard]] inline std::array<double, 3> sampleRainbow(const double normalized) noexcept
{
    const double value = std::clamp(normalized, 0.0, 1.0);
    const double hue = (2.0 / 3.0) * (1.0 - value);
    const double scaledHue = hue * 6.0;
    const int sector = static_cast<int>(std::floor(scaledHue)) % 6;
    const double fraction = scaledHue - std::floor(scaledHue);
    switch (sector)
    {
    case 0: return {1.0, fraction, 0.0};
    case 1: return {1.0 - fraction, 1.0, 0.0};
    case 2: return {0.0, 1.0, fraction};
    case 3: return {0.0, 1.0 - fraction, 1.0};
    case 4: return {fraction, 0.0, 1.0};
    default: return {1.0, 0.0, 1.0 - fraction};
    }
}

enum class SurfaceShadingMode
{
    Flat,
    Gouraud,
    Phong
};

/** Shared normalized opacity contract, independent of scalar/color data ranges. */
namespace GraphicsOpacity
{
inline constexpr double kMinimum = 0.0;
inline constexpr double kMaximum = 1.0;
/** @brief Validates an opacity before applying render appearance. */
[[nodiscard]] inline bool isValid(double value) noexcept
{
    return std::isfinite(value) && value >= kMinimum && value <= kMaximum;
}
}

/** @brief Validates one normalized RGB appearance component. */
[[nodiscard]] inline bool graphicsRgbComponentIsValid(double value) noexcept
{
    return std::isfinite(value) && value >= GraphicsColorOptions::kMinimumRgbComponent
        && value <= GraphicsColorOptions::kMaximumRgbComponent;
}

/** @brief Validates normalized RGB appearance independently of opacity. */
[[nodiscard]] inline bool graphicsRgbIsValid(const std::array<double, 3>& rgb) noexcept
{
    return std::all_of(rgb.begin(), rgb.end(), graphicsRgbComponentIsValid);
}

/** @brief Stores surface geometry/style independently of shared color mapping. */
struct SurfaceAppearance
{
    SurfaceShadingMode shadingMode = SurfaceShadingMode::Phong;
    std::array<double, 3> edgeColor{0.08, 0.08, 0.08};
    double opacity = 1.0;
    bool showEdges = false;
    bool wireframe = false;
    bool backfaceCulling = false;
};

/** @brief Combines independent surface appearance with the consumer color policy. */
struct SurfaceRenderOptions : ColorMappingSettings, SurfaceAppearance {};

/** @brief Stores point appearance independently of shared color mapping. */
struct PointCloudAppearance
{
    /** Supported point-size envelope shared by editors and render commands. */
    static constexpr double kMinimumPointSize = 1.0;
    static constexpr double kMaximumPointSize = 100.0;
    double pointSize = 1.0;
    double opacity = 1.0;
    bool renderPointsAsSpheres = false;
    bool lighting = false;
};

/** @brief Returns the first invalid surface field, or null for valid appearance. */
[[nodiscard]] inline const char* graphicsSurfaceAppearanceInvalidField(const SurfaceAppearance& options) noexcept
{
    if (options.shadingMode != SurfaceShadingMode::Flat && options.shadingMode != SurfaceShadingMode::Gouraud
        && options.shadingMode != SurfaceShadingMode::Phong) return "shading";
    if (!GraphicsOpacity::isValid(options.opacity)) return "opacity";
    constexpr std::array<const char*, 3> fields{"edgeColor[0]", "edgeColor[1]", "edgeColor[2]"};
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (!graphicsRgbComponentIsValid(options.edgeColor[i])) return fields[i];
    }
    return nullptr;
}

/** @brief Validates surface appearance through the field-diagnostic authority. */
[[nodiscard]] inline bool graphicsSurfaceAppearanceIsValid(const SurfaceAppearance& options) noexcept
{
    return graphicsSurfaceAppearanceInvalidField(options) == nullptr;
}

/** @brief Returns the first invalid point field, or null for valid appearance. */
[[nodiscard]] inline const char* graphicsPointCloudAppearanceInvalidField(const PointCloudAppearance& options) noexcept
{
    if (!std::isfinite(options.pointSize) || options.pointSize < PointCloudAppearance::kMinimumPointSize
        || options.pointSize > PointCloudAppearance::kMaximumPointSize) return "pointSize";
    if (!GraphicsOpacity::isValid(options.opacity)) return "opacity";
    return nullptr;
}

/** @brief Validates point appearance through the field-diagnostic authority. */
[[nodiscard]] inline bool graphicsPointCloudAppearanceIsValid(const PointCloudAppearance& options) noexcept
{
    return graphicsPointCloudAppearanceInvalidField(options) == nullptr;
}

/** @brief Combines independent point appearance with the consumer color policy. */
struct PointCloudRenderOptions : ColorMappingSettings, PointCloudAppearance
{
    PointCloudRenderOptions()
    {
        colorMode = ColorMode::Automatic;
        scalarSource = ScalarFieldSource::Intensity;
    }
};
struct RangeImageDisplayOptions : ColorMappingSettings
{
    RangeImageDisplayOptions()
    {
        colorMode = ColorMode::Rainbow;
        scalarSource = ScalarFieldSource::Height;
    }
};

/** @brief Compares surface appearance and the inherited color policy. */
[[nodiscard]] inline bool operator==(const SurfaceRenderOptions& a, const SurfaceRenderOptions& b) noexcept
{
    return static_cast<const ColorMappingSettings&>(a) == static_cast<const ColorMappingSettings&>(b)
        && a.shadingMode == b.shadingMode && a.edgeColor == b.edgeColor && a.opacity == b.opacity
        && a.showEdges == b.showEdges && a.wireframe == b.wireframe && a.backfaceCulling == b.backfaceCulling;
}

/** @brief Compares point appearance and color policy. */
[[nodiscard]] inline bool operator==(const PointCloudRenderOptions& a, const PointCloudRenderOptions& b) noexcept
{
    return static_cast<const ColorMappingSettings&>(a) == static_cast<const ColorMappingSettings&>(b)
        && a.pointSize == b.pointSize && a.opacity == b.opacity
        && a.renderPointsAsSpheres == b.renderPointsAsSpheres && a.lighting == b.lighting;
}
