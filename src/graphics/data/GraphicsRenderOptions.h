#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

enum class ColorSource
{
    Auto,
    Rgb,
    Scalar,
    Height,
    Solid
};

enum class ColorMap
{
    Rainbow,
    Turbo,
    Viridis,
    Grayscale
};

enum class MissingColorDataFallback
{
    Auto,
    Height,
    Solid,
    Invalid
};

enum class ScalarFieldSource
{
    Height,
    Scalar,
    Intensity,
    Confidence
};

enum class ScalarRangeMode
{
    FrameAuto,
    FirstFrame,
    Fixed
};

using SurfaceColorMode = ColorSource;
using SurfaceScalarRangeMode = ScalarRangeMode;
using RangeImageScalarRangeMode = ScalarRangeMode;

/**
 * @brief Shared color-selection policy used independently by each display path.
 *
 * The containing Surface, PointCloud, or Range2D options own separate instances
 * of this value. Only the policy vocabulary and color-map sampler are shared.
 */
struct ColorMappingSettings
{
    ColorSource colorMode = ColorSource::Auto;
    ScalarFieldSource scalarSource = ScalarFieldSource::Height;
    ColorMap colorMap = ColorMap::Rainbow;
    ScalarRangeMode scalarRangeMode = ScalarRangeMode::FrameAuto;
    MissingColorDataFallback missingDataFallback = MissingColorDataFallback::Auto;
    double fixedScalarMin = 0.0;
    double fixedScalarMax = 1.0;
    std::array<double, 3> solidColor{0.82, 0.82, 0.86};
    std::array<double, 3> invalidColor{0.95, 0.15, 0.75};
};

[[nodiscard]] inline bool isColorSourceAvailable(const ColorSource source,
                                                  const bool hasRgb,
                                                  const bool hasScalar,
                                                  const bool hasHeight) noexcept
{
    switch (source)
    {
    case ColorSource::Auto:
        return hasRgb || hasScalar || hasHeight;
    case ColorSource::Rgb:
        return hasRgb;
    case ColorSource::Scalar:
        return hasScalar;
    case ColorSource::Height:
        return hasHeight;
    case ColorSource::Solid:
        return true;
    }

    return false;
}

/**
 * @brief Resolves the actual source without retaining a stale source from a prior frame.
 */
[[nodiscard]] inline ColorSource resolveColorSource(const ColorMappingSettings& settings,
                                                    const bool hasRgb,
                                                    const bool hasScalar,
                                                    const bool hasHeight) noexcept
{
    const auto resolveAutomatically = [=]() noexcept
    {
        if (hasRgb)
        {
            return ColorSource::Rgb;
        }
        if (hasScalar)
        {
            return ColorSource::Scalar;
        }
        if (hasHeight)
        {
            return ColorSource::Height;
        }
        return ColorSource::Solid;
    };

    if (isColorSourceAvailable(settings.colorMode, hasRgb, hasScalar, hasHeight))
    {
        if (settings.colorMode == ColorSource::Auto)
        {
            return resolveAutomatically();
        }
        return settings.colorMode;
    }

    switch (settings.missingDataFallback)
    {
    case MissingColorDataFallback::Auto:
        return resolveAutomatically();
    case MissingColorDataFallback::Height:
        return hasHeight ? ColorSource::Height : ColorSource::Solid;
    case MissingColorDataFallback::Solid:
    case MissingColorDataFallback::Invalid:
        return ColorSource::Solid;
    }

    return ColorSource::Solid;
}

[[nodiscard]] inline std::array<double, 3> sampleGraphicsColorMap(const ColorMap colorMap,
                                                                    const double normalized) noexcept
{
    const double value = std::clamp(normalized, 0.0, 1.0);

    if (colorMap == ColorMap::Grayscale)
    {
        return {value, value, value};
    }

    if (colorMap == ColorMap::Rainbow)
    {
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

    const auto interpolate = [value](const auto& points) noexcept
    {
        const double scaled = value * static_cast<double>(points.size() - 1U);
        const std::size_t index = std::min<std::size_t>(
            static_cast<std::size_t>(scaled), points.size() - 2U);
        const double fraction = scaled - static_cast<double>(index);
        return std::array<double, 3>{
            points[index][0] + (points[index + 1U][0] - points[index][0]) * fraction,
            points[index][1] + (points[index + 1U][1] - points[index][1]) * fraction,
            points[index][2] + (points[index + 1U][2] - points[index][2]) * fraction};
    };

    if (colorMap == ColorMap::Viridis)
    {
        static constexpr std::array<std::array<double, 3>, 6> points{{
            {0.267, 0.005, 0.329},
            {0.283, 0.141, 0.458},
            {0.254, 0.265, 0.530},
            {0.163, 0.471, 0.558},
            {0.478, 0.715, 0.518},
            {0.993, 0.906, 0.144}}};
        return interpolate(points);
    }

    static constexpr std::array<std::array<double, 3>, 7> points{{
        {0.190, 0.071, 0.232},
        {0.276, 0.264, 0.553},
        {0.146, 0.529, 0.761},
        {0.116, 0.745, 0.678},
        {0.478, 0.820, 0.318},
        {0.906, 0.706, 0.196},
        {0.941, 0.145, 0.102}}};
    return interpolate(points);
}

enum class SurfaceShadingMode
{
    Flat,
    Gouraud,
    Phong
};

struct SurfaceRenderOptions : ColorMappingSettings
{
    SurfaceShadingMode shadingMode = SurfaceShadingMode::Phong;
    std::array<double, 3> edgeColor{0.08, 0.08, 0.08};
    double opacity = 1.0;
    bool showEdges = false;
    bool wireframe = false;
    bool backfaceCulling = false;
};

struct PointCloudRenderOptions : ColorMappingSettings
{
    PointCloudRenderOptions()
    {
        colorMode = ColorSource::Auto;
        scalarSource = ScalarFieldSource::Intensity;
        solidColor = {0.90, 0.90, 0.95};
    }

    double pointSize = 1.0;
    double opacity = 1.0;
    bool renderPointsAsSpheres = false;
    bool lighting = false;
};

struct RangeImageDisplayOptions : ColorMappingSettings
{
    RangeImageDisplayOptions()
    {
        colorMode = ColorSource::Scalar;
        colorMap = ColorMap::Grayscale;
        scalarSource = ScalarFieldSource::Scalar;
    }
};
