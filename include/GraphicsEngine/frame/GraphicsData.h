#pragma once

/**
 * @file GraphicsData.h
 * @brief Defines the sensor-independent measurements: ranges, point clouds and surfaces.
 *
 * This is the engine input data layer used to avoid exposing SDK, VTK, or PCL
 * types in the public rendering API.
 */

#include "GraphicsField.h"
#include "GraphicsImage.h"
#include "MeasurementField.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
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

/** One more value for each sample of a Range or for each point, for example a reflectance. */
struct ScalarField
{
    std::string name;
    GraphicsField values;
    /** Optional: the name to show, the unit and more. */
    MeasurementFieldDescriptor descriptor;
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
    /**
     * Other measurements. Each has a name that no other has. Height, Intensity and Confidence are not possible, because
     * the points that are derived from a Range call its own fields so.
     */
    std::vector<ScalarField> scalarFields;

    /** Semantic descriptor for z/range samples. A producer with calibrated heights says so. */
    MeasurementFieldDescriptor rangeField{
        "range",
        "Range",
        "",
        MeasurementValueDomain::Native,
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

    /** True when X/Y are a regular UniformPhysical grid in `lengthUnit`. The sign of a scale is its orientation. */
    [[nodiscard]] bool hasUniformPhysicalXY() const noexcept
    {
        return xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical
            && std::isfinite(xScale) && std::isfinite(yScale)
            && std::isfinite(xOffset) && std::isfinite(yOffset)
            && std::fabs(xScale) >= (std::numeric_limits<double>::min)()
            && std::fabs(yScale) >= (std::numeric_limits<double>::min)();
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
 * @brief What a point cloud and a surface have in common: points, and what was measured at them.
 *
 * It holds no samples. Its fields refer to channels of source components in the same frame. A channel of the points
 * has one row with a sample for each point. GraphicsFrame::read() opens them.
 */
struct GraphicsPointSet
{
    /** 0 if nothing was measured. The coordinates and the other fields have no samples then. */
    std::size_t pointCount = 0U;

    /** Unit of the calibrated `x`, `y` and `z`. */
    GraphicsLengthUnit lengthUnit = GraphicsLengthUnit::Unspecified;

    /** The coordinates. A point is only shown if all three are valid. */
    GraphicsField x;
    GraphicsField y;
    GraphicsField z;

    GraphicsColorField color;
    /** Other measurements. A view that does not ask for one by name shows the first. */
    std::vector<ScalarField> scalarFields;
};

/** @brief Measured points without an order. */
struct PointCloudData : GraphicsPointSet
{
    /** Whether the description is complete and consistent. Only the frame can check the channels that it names. */
    [[nodiscard]] bool isValid() const noexcept;
};

/** @brief A surface of triangles between points. */
struct SurfaceMeshData : GraphicsPointSet
{
    /** 0 if the points have no triangles. `triangles` has no samples then. */
    std::size_t triangleCount = 0U;
    /** Integers in rows of three: the indices of the points of one triangle. */
    GraphicsChannelRef triangles;

    /** Whether the description is complete and consistent. Only the frame can check the channels that it names. */
    [[nodiscard]] bool isValid() const noexcept;
};

/** The first 3D view that the producer suggests. A viewer replaces a direction or a distance that it cannot use. */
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
/** How many scalar fields a resource can have. */
inline constexpr std::size_t kMaximumScalarFields = 65535U;

[[nodiscard]] inline bool isKnown(const GraphicsLengthUnit unit) noexcept
{
    return static_cast<unsigned>(unit) <= static_cast<unsigned>(GraphicsLengthUnit::Unspecified);
}

/** Why a field cannot be used, or null. An empty field is not a problem. */
[[nodiscard]] inline const char* fieldProblem(const GraphicsField& field) noexcept
{
    if (!std::isfinite(field.scale) || !std::isfinite(field.offset)) return "scales and offsets must be finite";
    if (!field && field.validity) return "a field has validity but no samples";
    // With it every sample would have the same value, whatever was measured.
    if (field && field.scale == 0.0) return "the scale of a field must not be zero";
    return nullptr;
}

/** Why a scalar field cannot be used, or null. It needs samples if there is something that they belong to. */
[[nodiscard]] inline const char* scalarFieldProblem(const ScalarField& field, const bool needsSamples = true) noexcept
{
    if (!field.values && needsSamples) return "a scalar field has no samples";
    return fieldProblem(field.values);
}

/** Whether a scalar field of a Range cannot have this name, because a field that every Range can have uses it. */
[[nodiscard]] inline bool isRangeFieldName(const std::string_view name) noexcept
{
    return name == "Height" || name == "Intensity" || name == "Confidence";
}

/** Why a resource cannot have these scalar fields, or null. Views, analyses and files find a field by its name. */
[[nodiscard]] inline const char* scalarFieldsProblem(const std::vector<ScalarField>& fields,
                                                     const bool needSamples = true) noexcept
{
    if (fields.size() > kMaximumScalarFields) return "there are too many scalar fields";
    for (std::size_t index = 0U; index < fields.size(); ++index)
    {
        if (fields[index].name.empty()) return "a scalar field needs a name";
        for (std::size_t other = 0U; other < index; ++other)
            if (fields[other].name == fields[index].name) return "two scalar fields have the same name";
        if (const char* const problem = scalarFieldProblem(fields[index], needSamples)) return problem;
    }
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
    if (const char* const problem = scalarFieldsProblem(range.scalarFields)) return problem;
    for (const ScalarField& field : range.scalarFields)
        if (isRangeFieldName(field.name)) return "a scalar field has the name of a field that every Range can have";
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

/** Rules shared by point clouds and surfaces. */
[[nodiscard]] inline const char* pointProblem(const GraphicsPointSet& points) noexcept
{
    if (points.pointCount > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return "there are too many points";
    const bool hasPoints = points.pointCount != 0U;
    if (hasPoints && (!points.x || !points.y || !points.z)) return "X, Y and Z need samples";
    for (const GraphicsField* const field : {&points.x, &points.y, &points.z})
        if (const char* const problem = fieldProblem(*field)) return problem;
    if (points.color && !(points.color.red && points.color.green && points.color.blue))
        return "a color needs red, green and blue";
    if (!isKnown(points.lengthUnit)) return "the length unit is unknown";
    return scalarFieldsProblem(points.scalarFields, hasPoints);
}

[[nodiscard]] inline const char* payloadProblem(const PointCloudData& cloud) noexcept { return pointProblem(cloud); }

[[nodiscard]] inline const char* payloadProblem(const SurfaceMeshData& surface) noexcept
{
    if (const char* const problem = pointProblem(surface)) return problem;
    if (surface.triangleCount != 0U && !surface.triangles) return "the triangles have no samples";
    if (surface.triangleCount > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return "there are too many triangles";
    return nullptr;
}

/** Calls @p visit(reference) for every channel that an image, a Range, a point cloud or a surface names. */
template <typename Payload, typename Visitor>
void forEachChannelRef(Payload& payload, Visitor&& visit)
{
    if constexpr (std::is_same_v<std::remove_const_t<Payload>, GraphicsImage>)
    {
        for (auto& reference : payload.channels)
            if (reference) visit(reference);
    }
    else
    {
        const auto visitField = [&visit](auto& field) {
            if (field.samples) visit(field.samples);
            if (field.validity) visit(field.validity);
        };
        for (auto* const field : {&payload.z, &payload.x, &payload.y}) visitField(*field);
        if constexpr (std::is_same_v<std::remove_const_t<Payload>, RangeFrame>)
            for (auto* const field : {&payload.intensity, &payload.confidence}) visitField(*field);
        for (auto& field : payload.scalarFields) visitField(field.values);
        for (auto* const reference : {&payload.color.red, &payload.color.green, &payload.color.blue})
            if (*reference) visit(*reference);
        if constexpr (std::is_same_v<std::remove_const_t<Payload>, SurfaceMeshData>)
            if (payload.triangles) visit(payload.triangles);
    }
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
