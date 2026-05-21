#pragma once

#include <array>

enum class SurfaceColorMode
{
    Auto,
    Rgb,
    Scalar,
    Height,
    Solid
};

enum class SurfaceScalarRangeMode
{
    FrameAuto,
    FirstFrame,
    Fixed
};

enum class SurfaceShadingMode
{
    Flat,
    Gouraud,
    Phong
};

struct SurfaceRenderOptions
{
    SurfaceColorMode colorMode = SurfaceColorMode::Auto;
    SurfaceScalarRangeMode scalarRangeMode = SurfaceScalarRangeMode::FrameAuto;
    SurfaceShadingMode shadingMode = SurfaceShadingMode::Phong;
    double fixedScalarMin = 0.0;
    double fixedScalarMax = 1.0;
    std::array<double, 3> solidColor{0.82, 0.82, 0.86};
    std::array<double, 3> edgeColor{0.08, 0.08, 0.08};
    double opacity = 1.0;
    bool showEdges = false;
    bool wireframe = false;
    bool backfaceCulling = false;
};

enum class RangeImageScalarRangeMode
{
    FrameAuto,
    FirstFrame,
    Fixed
};

struct RangeImageDisplayOptions
{
    RangeImageScalarRangeMode scalarRangeMode = RangeImageScalarRangeMode::FrameAuto;
    double fixedScalarMin = 0.0;
    double fixedScalarMax = 1.0;
};

