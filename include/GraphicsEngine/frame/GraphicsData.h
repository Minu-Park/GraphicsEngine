#pragma once

/**
 * @file GraphicsData.h
 * @brief Defines sensor-independent RangeFrame and PointCloudData buffer models.
 *
 * This is the engine input data layer used to avoid exposing SDK, VTK, or PCL
 * types in the public rendering API.
 */

#include "GraphicsField.h"
#include "GraphicsSpan.h"
#include "MeasurementField.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

/**
 * @brief Shared data structure for range/depth/height frames.
 *
 * @details
 * `lengthUnit` identifies the adapter-native unit; render paths convert to
 * their required coordinate unit explicitly and numeric presentation may
 * select millimeters or micrometers.
 */
/** Identifies the source length unit of RangeFrame geometry and samples. */
enum class GraphicsLengthUnit : std::uint8_t
{
    // Frame records store these values: only append.
    Millimeter,
    Micrometer,
    Nanometer,
    Unspecified
};

[[nodiscard]] constexpr double convertGraphicsLength(
    const double value,
    const GraphicsLengthUnit sourceUnit,
    const GraphicsLengthUnit targetUnit) noexcept
{
    // Unspecified means bare numbers, not an implicit millimeter source or
    // target. No conversion in either direction keeps unitless data and its
    // request metadata (for example a histogram bin width) on the same scale.
    if (sourceUnit == targetUnit
        || sourceUnit == GraphicsLengthUnit::Unspecified
        || targetUnit == GraphicsLengthUnit::Unspecified)
    {
        return value;
    }

    const double millimeters = sourceUnit == GraphicsLengthUnit::Nanometer
        ? value * 0.000001
        : (sourceUnit == GraphicsLengthUnit::Micrometer ? value * 0.001 : value);
    return targetUnit == GraphicsLengthUnit::Nanometer
        ? millimeters * 1000000.0
        : (targetUnit == GraphicsLengthUnit::Micrometer ? millimeters * 1000.0 : millimeters);
}

[[nodiscard]] constexpr const char* graphicsLengthUnitSymbol(const GraphicsLengthUnit unit) noexcept
{
    if (unit == GraphicsLengthUnit::Unspecified) return "";
    return unit == GraphicsLengthUnit::Nanometer
        ? "nm"
        : (unit == GraphicsLengthUnit::Micrometer ? "\xC2\xB5m" : "mm");
}

enum class RangeFrameXYCoordinateMode
{
    // Frame records store these values: only append.
    /** Uncalibrated image grid; X/Y are pixel indices. */
    PixelGrid,
    /** Uniform X/Y calibration described by scale and offset. */
    UniformPhysical,
    /** Per-sample X/Y coordinates supplied by the producer. */
    ExplicitXY,
    /** Regular physical grid with two non-collinear, double-precision XY basis vectors. */
    AffinePhysical
};

/**
 * @brief A grid of measured heights, and what else was measured at the same places.
 *
 * It holds no samples. Its fields refer to channels of source components in the same frame, and each channel must have
 * `width * height` samples. GraphicsFrame::read() opens them.
 */
struct RangeFrame
{
    int width = 0;
    int height = 0;

    /** Unit of the calibrated `z`, `x` and `y` and of the scales and offsets below. */
    GraphicsLengthUnit lengthUnit = GraphicsLengthUnit::Unspecified;

    /** Height or distance. Every Range has it. */
    GraphicsField z;

    /**
     * Where a sample lies in X/Y. The default claims no distances: X/Y are the column and the row. Z is physical in
     * every mode.
     */
    RangeFrameXYCoordinateMode xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
    /**
     * UniformPhysical: X = xOffset + column * xScale and Y = yOffset + row * yScale.
     * AffinePhysical also adds row * xRowStep to X and column * yColumnStep to Y.
     */
    double xScale = 1.0;
    double yScale = 1.0;
    double xOffset = 0.0;
    double yOffset = 0.0;
    double xRowStep = 0.0;
    double yColumnStep = 0.0;
    /** ExplicitXY: a coordinate for each sample. */
    GraphicsField x;
    GraphicsField y;

    /** What was measured besides the height. A sample can be valid here although its height is not. */
    GraphicsField intensity;
    GraphicsField confidence;
    GraphicsColorField color;

    /** Semantic descriptor for z/range samples. */
    MeasurementFieldDescriptor rangeField{
        "range",
        "Range",
        "",
        MeasurementValueDomain::Calibrated,
        MeasurementSampleKind::GridSample,
        0};
    /** Semantic descriptor for the optional intensity samples. */
    MeasurementFieldDescriptor intensityField{
        "intensity",
        "Intensity",
        "",
        MeasurementValueDomain::Native,
        MeasurementSampleKind::GridSample,
        0};
    /** Semantic descriptor for the optional confidence samples. */
    MeasurementFieldDescriptor confidenceField{
        "confidence",
        "Confidence",
        "",
        MeasurementValueDomain::Native,
        MeasurementSampleKind::GridSample,
        0};

    std::string sensorType;
    std::string frameId;

    /** Whether the description is complete and consistent. Only the frame can check the channels that it names. */
    [[nodiscard]] bool isValid() const noexcept;

    /** True when Surface3D/world X/Y must use column/row indices. */
    [[nodiscard]] bool usesPixelGridXY() const noexcept
    {
        return xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid;
    }

    /** True when X/Y are a regular UniformPhysical pitch in `lengthUnit`. */
    [[nodiscard]] bool hasUniformPhysicalXY() const noexcept
    {
        return xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical
            && std::isfinite(xScale) && std::isfinite(yScale)
            && std::isfinite(xOffset) && std::isfinite(yOffset)
            && xScale > 0.0 && yScale > 0.0;
    }

    /** True when the physical grid has a finite, non-degenerate affine basis. */
    [[nodiscard]] bool hasAffinePhysicalXY() const noexcept
    {
        const double determinant = xScale * yScale - xRowStep * yColumnStep;
        return xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical
            && std::isfinite(xScale) && std::isfinite(yScale)
            && std::isfinite(xRowStep) && std::isfinite(yColumnStep)
            && std::isfinite(xOffset) && std::isfinite(yOffset)
            && std::isfinite(determinant) && determinant != 0.0;
    }

    /** True when X/Y are physical coordinates rather than pixel indices. */
    [[nodiscard]] bool hasPhysicalXY() const noexcept
    {
        switch (xyCoordinateMode)
        {
        case RangeFrameXYCoordinateMode::PixelGrid: return false;
        case RangeFrameXYCoordinateMode::ExplicitXY: return x && y;
        case RangeFrameXYCoordinateMode::AffinePhysical: return hasAffinePhysicalXY();
        case RangeFrameXYCoordinateMode::UniformPhysical: break;
        }
        return std::isfinite(xScale) && std::isfinite(yScale) && std::isfinite(xOffset) && std::isfinite(yOffset);
    }

    /** True when this grid may derive a physical PointCloudData cache. */
    [[nodiscard]] bool canDerivePointCloud() const noexcept { return isValid() && hasPhysicalXY(); }

    /** True when this grid may be shown as a Surface3D height map. */
    [[nodiscard]] bool canDeriveSurface() const noexcept { return isValid(); }
};

/**
 * @brief RangeFrame field used by numeric and presentation consumers.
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

/** The field of a Range; it can be empty. */
[[nodiscard]] inline const GraphicsField& rangeFrameField(const RangeFrame& frame, const RangeFrameChannel channel) noexcept
{
    return channel == RangeFrameChannel::Intensity ? frame.intensity
        : channel == RangeFrameChannel::Confidence ? frame.confidence
                                                   : frame.z;
}

[[nodiscard]] inline bool rangeFrameHasChannel(const RangeFrame& frame, const RangeFrameChannel channel) noexcept
{
    return frame.isValid() && rangeFrameField(frame, channel);
}

/**
 * @brief Shared point-cloud input structure for renderers and the host engine.
 *
 * @details
 * The contiguous buffers keep the public API independent of external libraries.
 */
struct ScalarField
{
    std::string name;
    GraphicsSpan<float> values;
    /** Optional semantic metadata for the scalar field. */
    MeasurementFieldDescriptor descriptor;

    [[nodiscard]] bool isValidFor(const std::size_t pointCount) const noexcept
    {
        return !values.empty() && values.size() == pointCount;
    }
};

struct PointCloudData
{
    /** Unit of the XYZ coordinates. */
    GraphicsLengthUnit coordinateUnit = GraphicsLengthUnit::Millimeter;
    GraphicsSpan<float> xyz;
    GraphicsSpan<std::uint8_t> rgb;
    std::vector<ScalarField> scalarFields;

    [[nodiscard]] bool isValid() const noexcept;
};

/**
 * @brief Shared 3D surface/mesh structure without SDK-specific types.
 *
 * @details
 * xyz contains point count * 3 floats; every three triangle indices form one
 * triangle. Scalars and RGB are optional and must match the point count.
 */
struct SurfaceMeshData
{
    /** Unit of the XYZ coordinates. */
    GraphicsLengthUnit coordinateUnit = GraphicsLengthUnit::Millimeter;
    GraphicsSpan<float> xyz;
    GraphicsSpan<std::uint32_t> triangles;
    GraphicsSpan<float> scalars;
    GraphicsSpan<std::uint8_t> rgb;
    std::vector<ScalarField> scalarFields;

    [[nodiscard]] bool isValid() const noexcept;
};

struct InitialView3D
{
    std::array<double, 3> lookDirection{0.0, 0.0, 1.0};
    std::array<double, 3> viewUp{0.0, 1.0, 0.0};
    double distanceScale = 1.0;
    bool parallelProjection = false;

    [[nodiscard]] bool operator==(const InitialView3D& other) const noexcept
    {
        return lookDirection == other.lookDirection
            && viewUp == other.viewUp
            && distanceScale == other.distanceScale
            && parallelProjection == other.parallelProjection;
    }

    [[nodiscard]] bool operator!=(const InitialView3D& other) const noexcept
    {
        return !(*this == other);
    }
};

namespace graphics_frame_detail
{
[[nodiscard]] inline bool isKnown(const GraphicsLengthUnit unit) noexcept
{
    return static_cast<unsigned>(unit) <= static_cast<unsigned>(GraphicsLengthUnit::Unspecified);
}

[[nodiscard]] inline bool isKnown(const MeasurementFieldDescriptor& field) noexcept
{
    return static_cast<unsigned>(field.domain) <= static_cast<unsigned>(MeasurementValueDomain::Displayed)
        && static_cast<unsigned>(field.sampleKind) <= static_cast<unsigned>(MeasurementSampleKind::Scalar);
}

/** Why a field cannot be used, or null. An empty field is not a problem. */
[[nodiscard]] inline const char* fieldProblem(const GraphicsField& field) noexcept
{
    if (!std::isfinite(field.scale) || !std::isfinite(field.offset)) return "scales and offsets must be finite";
    if (!field && field.validity) return "a field has validity but no samples";
    return nullptr;
}

/** Why a frame cannot hold @p range, or null. The frame also checks the channels that the fields name. */
[[nodiscard]] inline const char* payloadProblem(const RangeFrame& range) noexcept
{
    if (range.width <= 0 || range.height <= 0) return "width and height must be positive";
    if (range.height > (std::numeric_limits<int>::max)() / range.width) return "the grid is too large";
    if (!range.z) return "there are no Z samples";
    for (const GraphicsField* const field : {&range.z, &range.x, &range.y, &range.intensity, &range.confidence})
        if (const char* const problem = fieldProblem(*field)) return problem;
    if (range.color && !(range.color.red && range.color.green && range.color.blue))
        return "a color needs red, green and blue";
    if (!isKnown(range.lengthUnit)) return "the length unit is unknown";
    if (static_cast<unsigned>(range.xyCoordinateMode) > static_cast<unsigned>(RangeFrameXYCoordinateMode::AffinePhysical))
        return "the X/Y coordinate mode is unknown";
    if (static_cast<bool>(range.x) != static_cast<bool>(range.y)) return "X and Y need samples each, or none";
    if (range.xyCoordinateMode == RangeFrameXYCoordinateMode::ExplicitXY && !range.x)
        return "explicit X/Y coordinates are missing";
    if (range.xyCoordinateMode != RangeFrameXYCoordinateMode::ExplicitXY && range.x)
        return "X and Y samples need the ExplicitXY coordinate mode";
    if (!isKnown(range.rangeField) || !isKnown(range.intensityField) || !isKnown(range.confidenceField))
        return "a field descriptor has an unknown domain or sample kind";
    for (const double value : {range.xScale, range.yScale, range.xOffset, range.yOffset})
        if (!std::isfinite(value)) return "scales and offsets must be finite";
    if (range.xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid
        && (range.xScale != 1.0 || range.yScale != 1.0 || range.xOffset != 0.0 || range.yOffset != 0.0))
        return "X and Y scales and offsets need the UniformPhysical coordinate mode";
    if (range.xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical)
    {
        if (!range.hasAffinePhysicalXY()) return "the affine XY basis must be finite and non-degenerate";
    }
    else if (range.xRowStep != 0.0 || range.yColumnStep != 0.0)
        return "off-diagonal XY steps need the AffinePhysical coordinate mode";
    if (range.xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical)
        for (const double scale : {range.xScale, range.yScale})
            if (std::fabs(scale) < (std::numeric_limits<double>::min)()) return "the X and Y scales must not be zero";
    return nullptr;
}

/** Calls @p visit(reference) for every channel that a Range names. */
template <typename Range, typename Visitor>
void forEachChannelRef(Range& range, Visitor&& visit)
{
    for (auto* const field : {&range.z, &range.x, &range.y, &range.intensity, &range.confidence})
    {
        if (field->samples) visit(field->samples);
        if (field->validity) visit(field->validity);
    }
    for (auto* const reference : {&range.color.red, &range.color.green, &range.color.blue})
        if (*reference) visit(*reference);
}

/** Rules shared by point clouds and surfaces: coordinates, colors and scalar fields of the points. */
template <typename Geometry>
[[nodiscard]] const char* pointProblem(const Geometry& geometry) noexcept
{
    if (geometry.xyz.empty() || geometry.xyz.size() % 3U != 0U) return "XYZ needs three values for each point";
    if (!geometry.rgb.empty() && geometry.rgb.size() != geometry.xyz.size())
        return "RGB needs three values for each point";
    if (!isKnown(geometry.coordinateUnit)) return "the coordinate unit is unknown";
    for (const ScalarField& field : geometry.scalarFields)
    {
        if (!field.isValidFor(geometry.xyz.size() / 3U)) return "a scalar field needs one value for each point";
        if (!isKnown(field.descriptor)) return "a scalar field has an unknown domain or sample kind";
    }
    return nullptr;
}

[[nodiscard]] inline const char* payloadProblem(const PointCloudData& cloud) noexcept { return pointProblem(cloud); }

/** The rules of a surface that need no sample. */
[[nodiscard]] inline const char* structureProblem(const SurfaceMeshData& surface) noexcept
{
    if (const char* const problem = pointProblem(surface)) return problem;
    const std::size_t points = surface.xyz.size() / 3U;
    if (!surface.scalars.empty() && surface.scalars.size() != points) return "scalars need one value for each point";
    if (surface.triangles.empty() || surface.triangles.size() % 3U != 0U)
        return "triangles need three point indices each";
    return nullptr;
}

[[nodiscard]] inline const char* payloadProblem(const SurfaceMeshData& surface) noexcept
{
    if (const char* const problem = structureProblem(surface)) return problem;
    const std::size_t points = surface.xyz.size() / 3U;
    for (const std::uint32_t index : surface.triangles)
        if (index >= points) return "a triangle refers to a point that does not exist";
    return nullptr;
}

[[nodiscard]] inline bool isUsable(const InitialView3D& view) noexcept
{
    bool finite = std::isfinite(view.distanceScale);
    for (const double value : view.lookDirection) finite = finite && std::isfinite(value);
    for (const double value : view.viewUp) finite = finite && std::isfinite(value);
    return finite;
}
} // namespace graphics_frame_detail

inline bool RangeFrame::isValid() const noexcept { return graphics_frame_detail::payloadProblem(*this) == nullptr; }
inline bool PointCloudData::isValid() const noexcept { return graphics_frame_detail::payloadProblem(*this) == nullptr; }
inline bool SurfaceMeshData::isValid() const noexcept { return graphics_frame_detail::payloadProblem(*this) == nullptr; }
