#pragma once

/**
 * @file GraphicsData.h
 * @brief Defines sensor-independent RangeFrame and PointCloudData buffer models.
 *
 * This is the engine input data layer used to avoid exposing SDK, VTK, or PCL
 * types in the public rendering API.
 */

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
 * Sensor-specific formats are normalized to RangeFrame before they reach the
 * renderer.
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

namespace GraphicsRangeGeometry::detail { struct RangeCoordinateAccess; }

struct RangeFrame
{
    int width = 0;
    int height = 0;

    /** Use Unspecified when the producer has no source unit. Geometry uses mm as its default. */
    GraphicsLengthUnit lengthUnit = GraphicsLengthUnit::Millimeter;

    double xScale = 1.0;
    double yScale = 1.0;
    double zScale = 1.0;

    double xOffset = 0.0;
    double yOffset = 0.0;
    double zOffset = 0.0;
    /**
     * Where a sample lies in X/Y. Set UniformPhysical together with the X/Y scales and offsets, and ExplicitXY
     * together with the X/Y values. AffinePhysical uses the six double basis and origin
     * coefficients without X/Y sample arrays: a frame that has them without the mode is refused. The default claims no
     * distances: X/Y are pixel indices. Z is physical in every mode.
     */
    RangeFrameXYCoordinateMode xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;

    // Adapter-provided depth/range samples. physicalZAt() is the canonical
    // physical Z domain consumed by Range2D and derived 3D views.
    GraphicsSpan<float> zValues;
    GraphicsSpan<float> xValues;
    GraphicsSpan<float> yValues;
    // Range/depth geometry validity mask. It is intentionally scoped to the
    // range field; auxiliary channel masks below are independent.
    GraphicsSpan<std::uint8_t> validMask;
    // Optional field-specific validity masks. Auxiliary channels must not be
    // rejected merely because the range/depth sample at the same pixel is
    // invalid; their own mask (or finite sample value) is authoritative.
    GraphicsSpan<std::uint8_t> intensityValidMask;
    GraphicsSpan<std::uint8_t> confidenceValidMask;
    GraphicsSpan<float> intensity;
    GraphicsSpan<float> confidence;
    // Optional unscaled sensor codes for Mono-style Range2D presentation.
    // Geometry, hover, analysis, and 3D rendering continue to use the float
    // values above; these samples only preserve a native integer view path.
    GraphicsSpan<std::uint16_t> rangeRaw;
    GraphicsSpan<std::uint16_t> intensityRaw;
    GraphicsSpan<std::uint16_t> confidenceRaw;
    GraphicsSpan<std::uint8_t> rgb;
    // Significant-bit precision of the corresponding unscaled raw channel, not
    // its storage container width. Adapters that know the sensor sample width
    // report it; adapters without that metadata leave 0 (unspecified). Depth-
    // raster imports use PNG `sBIT` when present, the bits needed by a PGM
    // `maxval`, and otherwise the container width. The value describes
    // precision only: import preserves stored sample codes, so an `sBIT`
    // left-shifted source keeps its aligned codes in `*Raw` and in the calibrated
    // values, and `rangeBits` does not undo or encode that shift. 0 is unspecified.
    std::uint8_t rangeBits = 0;
    std::uint8_t intensityBits = 0;
    std::uint8_t confidenceBits = 0;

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

    /**
     * Off-diagonal XY basis components, used only in AffinePhysical mode.
     * In lengthUnit: P(column,row) = (xOffset,yOffset)
     *   + column * (xScale,yColumnStep) + row * (xRowStep,yScale).
     * No per-sample X/Y planes are needed.
     */
    double xRowStep = 0.0;
    double yColumnStep = 0.0;

    /**
     * @brief Reports whether every channel has `width * height` samples and the calibration
     *        can be used: scales and offsets are finite, and uniform X/Y scales are not zero.
     */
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
            && xValues.empty() && yValues.empty()
            && std::isfinite(xScale) && std::isfinite(yScale)
            && std::isfinite(xOffset) && std::isfinite(yOffset)
            && xScale > 0.0 && yScale > 0.0;
    }

    /** True when the physical grid has a finite, non-degenerate affine basis. */
    [[nodiscard]] bool hasAffinePhysicalXY() const noexcept
    {
        const double determinant = xScale * yScale - xRowStep * yColumnStep;
        return xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical
            && xValues.empty() && yValues.empty()
            && std::isfinite(xScale) && std::isfinite(yScale)
            && std::isfinite(xRowStep) && std::isfinite(yColumnStep)
            && std::isfinite(xOffset) && std::isfinite(yOffset)
            && std::isfinite(determinant) && determinant != 0.0;
    }

    /** True when X/Y are physical coordinates rather than pixel indices. */
    [[nodiscard]] bool hasPhysicalXY() const noexcept
    {
        if (xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid)
        {
            return false;
        }
        if (xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical)
        {
            return hasAffinePhysicalXY();
        }
        if (!xValues.empty())
        {
            return xValues.size() == yValues.size();
        }
        return std::isfinite(xScale) && std::isfinite(yScale)
            && std::isfinite(xOffset) && std::isfinite(yOffset);
    }

    /** True when this grid may derive a physical PointCloudData cache. */
    [[nodiscard]] bool canDerivePointCloud() const noexcept
    {
        return isValid() && std::isfinite(zScale) && std::isfinite(zOffset) && hasPhysicalXY();
    }

    /** True when this grid may be shown as a Surface3D height map. */
    [[nodiscard]] bool canDeriveSurface() const noexcept
    {
        return isValid() && std::isfinite(zScale) && std::isfinite(zOffset)
            && (usesPixelGridXY() || hasPhysicalXY());
    }

    /**
     * @brief Returns the valid physical height at a coordinate.
     *
     * @param x
     * Row-local X index in the range [0, width).
     *
     * @param y
     * Row-local Y index in the range [0, height).
     *
     * @return
     * Canonical physical Z in millimetres when the coordinate and mask are valid;
     * otherwise a quiet NaN.
     */
    [[nodiscard]] float physicalZAt(const int x, const int y) const
    {
        if (x < 0 || y < 0 || x >= width || y >= height)
        {
            return std::numeric_limits<float>::quiet_NaN();
        }

        const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                                + static_cast<std::size_t>(x);

        if (!rangeSampleIsValid(index))
        {
            return std::numeric_limits<float>::quiet_NaN();
        }

        return physicalZAt(index);
    }

    /**
     * @brief Returns whether the range/depth sample is valid at an index.
     *
     * @param index
     * Row-major sample index.
     *
     */
    [[nodiscard]] bool rangeSampleIsValid(const std::size_t index) const noexcept
    {
        if (index >= zValues.size())
        {
            return false;
        }

        return std::isfinite(zValues[index])
            && (validMask.empty() || (index < validMask.size() && validMask[index] != 0U));
    }

    /**
     * @brief Checks an optional field-specific validity mask.
     *
     * @param mask
     * Mask whose entries correspond to row-major samples.
     * @param index
     * Row-major sample index.
     *
     * @return True when no mask is supplied or the indexed entry is valid.
     */
    [[nodiscard]] static bool fieldSampleIsValid(const GraphicsSpan<std::uint8_t>& mask,
                                                 const std::size_t index) noexcept
    {
        return mask.empty() || (index < mask.size() && mask[index] != 0U);
    }

    /**
     * @brief Returns whether an intensity sample is valid at an index.
     *
     * @param index
     * Row-major sample index.
     *
     * @note The range/depth validity mask is intentionally not consulted.
     *       This keeps independent intensity measurements available when
     *       geometry is missing at the same pixel.
     */
    [[nodiscard]] bool intensitySampleIsValid(const std::size_t index) const noexcept
    {
        if (index >= intensity.size())
        {
            return false;
        }

        return fieldSampleIsValid(intensityValidMask, index)
            && std::isfinite(static_cast<double>(intensity[index]));
    }

    /**
     * @brief Returns whether a confidence sample is valid at an index.
     *
     * @param index
     * Row-major sample index.
     *
     * @note The range/depth validity mask is intentionally not consulted.
     */
    [[nodiscard]] bool confidenceSampleIsValid(const std::size_t index) const noexcept
    {
        if (index >= confidence.size())
        {
            return false;
        }

        return fieldSampleIsValid(confidenceValidMask, index)
            && std::isfinite(static_cast<double>(confidence[index]));
    }

    /**
     * @brief Returns the canonical physical Z value used by all display paths.
     *
     * Vendor-specific calibration and coordinate transforms belong to the
     * producing adapter. The neutral scale/offset metadata is applied here so
     * Range2D and derived Surface3D/PointCloud3D views share one Z domain.
     */
    [[nodiscard]] float physicalZAt(const std::size_t index) const noexcept
    {
        return physicalZAt(index, GraphicsLengthUnit::Millimeter);
    }

    /** Returns the physical Z value converted to the requested unit. */
    [[nodiscard]] float physicalZAt(
        const std::size_t index,
        const GraphicsLengthUnit outputUnit) const noexcept
    {
        return static_cast<float>(precisePhysicalZAt(index, outputUnit));
    }

    /**
     * Both physical XY coordinates of a row-major sample, without Float32
     * rounding. Neither the range value nor its validity mask determines XY.
     * PixelGrid has no physical XY. As with the older coordinate accessors,
     * an unavailable physical coordinate is NaN.
     */
    [[nodiscard]] std::array<double, 2> precisePhysicalXYAt(
        const std::size_t index,
        const GraphicsLengthUnit outputUnit = GraphicsLengthUnit::Millimeter) const noexcept
    {
        if (width <= 0 || height <= 0
            || index / static_cast<std::size_t>(width) >= static_cast<std::size_t>(height))
        {
            const auto missing = std::numeric_limits<double>::quiet_NaN();
            return {missing, missing};
        }
        const auto columns = static_cast<std::size_t>(width);
        return {precisePhysicalXAt(index, static_cast<int>(index % columns), outputUnit),
                precisePhysicalYAt(index, static_cast<int>(index / columns), outputUnit)};
    }

    /** Returns the physical X coordinate converted to the requested unit. */
    [[nodiscard]] float physicalXAt(
        const std::size_t index,
        const int x,
        const GraphicsLengthUnit outputUnit = GraphicsLengthUnit::Millimeter) const noexcept
    {
        return static_cast<float>(precisePhysicalXAt(index, x, outputUnit));
    }

    /** Returns the physical Y coordinate converted to the requested unit. */
    [[nodiscard]] float physicalYAt(
        const std::size_t index,
        const int y,
        const GraphicsLengthUnit outputUnit = GraphicsLengthUnit::Millimeter) const noexcept
    {
        return static_cast<float>(precisePhysicalYAt(index, y, outputUnit));
    }

    /**
     * @brief Returns Surface3D height-map X: column index for PixelGrid, else physical X.
     */
    [[nodiscard]] float heightMapXAt(
        const std::size_t index,
        const int x,
        const GraphicsLengthUnit outputUnit = GraphicsLengthUnit::Millimeter) const noexcept
    {
        if (usesPixelGridXY())
        {
            return static_cast<float>(x);
        }
        return physicalXAt(index, x, outputUnit);
    }

    /**
     * @brief Returns Surface3D height-map Y: row index for PixelGrid, else physical Y.
     */
    [[nodiscard]] float heightMapYAt(
        const std::size_t index,
        const int y,
        const GraphicsLengthUnit outputUnit = GraphicsLengthUnit::Millimeter) const noexcept
    {
        if (usesPixelGridXY())
        {
            return static_cast<float>(y);
        }
        return physicalYAt(index, y, outputUnit);
    }

    /**
     * @brief Returns whether a sample becomes a point of the derived physical point cloud.
     *
     * @param index Row-major sample index.
     * @param x Column of @p index.
     * @param y Row of @p index.
     *
     * @return True when the validity mask accepts the sample and its physical XYZ is finite.
     *
     * @note A derived point cloud keeps exactly these samples in row-major order,
     *       so this predicate also maps grid samples to point indices.
     */
    [[nodiscard]] bool physicalPointIsRenderable(const std::size_t index,
                                                 const int x,
                                                 const int y) const noexcept
    {
        if (index >= zValues.size()
            || (!validMask.empty() && (index >= validMask.size() || validMask[index] == 0U)))
        {
            return false;
        }

        return std::isfinite(physicalXAt(index, x))
            && std::isfinite(physicalYAt(index, y))
            && std::isfinite(physicalZAt(index));
    }

    /** @brief Row-major overload of physicalPointIsRenderable(index, x, y). */
    [[nodiscard]] bool physicalPointIsRenderable(const std::size_t index) const noexcept
    {
        if (width <= 0)
        {
            return false;
        }

        const auto columns = static_cast<std::size_t>(width);
        return physicalPointIsRenderable(index,
                                         static_cast<int>(index % columns),
                                         static_cast<int>(index / columns));
    }

private:
    // The renderer can subtract a local origin before narrowing to Float32.
    // Existing public physical-coordinate accessors retain their float contract.
    friend struct GraphicsRangeGeometry::detail::RangeCoordinateAccess;

    [[nodiscard]] double precisePhysicalZAt(
        const std::size_t index, const GraphicsLengthUnit outputUnit) const noexcept
    {
        if (index >= zValues.size())
        {
            return std::numeric_limits<double>::quiet_NaN();
        }

        const double value = zOffset + static_cast<double>(zValues[index]) * zScale;
        return convertGraphicsLength(value, lengthUnit, outputUnit);
    }

    [[nodiscard]] double precisePhysicalXAt(
        const std::size_t index,
        const int x,
        const GraphicsLengthUnit outputUnit) const noexcept
    {
        if (usesPixelGridXY())
        {
            return std::numeric_limits<double>::quiet_NaN();
        }
        if (!xValues.empty())
        {
            if (index >= xValues.size())
            {
                return std::numeric_limits<double>::quiet_NaN();
            }
            return convertGraphicsLength(xValues[index], lengthUnit, outputUnit);
        }

        const double value = xOffset + static_cast<double>(x) * xScale;
        if (xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical && width > 0)
        {
            const auto row = index / static_cast<std::size_t>(width);
            return convertGraphicsLength(value + static_cast<double>(row) * xRowStep, lengthUnit, outputUnit);
        }
        return convertGraphicsLength(value, lengthUnit, outputUnit);
    }

    [[nodiscard]] double precisePhysicalYAt(
        const std::size_t index,
        const int y,
        const GraphicsLengthUnit outputUnit) const noexcept
    {
        if (usesPixelGridXY())
        {
            return std::numeric_limits<double>::quiet_NaN();
        }
        if (!yValues.empty())
        {
            if (index >= yValues.size())
            {
                return std::numeric_limits<double>::quiet_NaN();
            }
            return convertGraphicsLength(yValues[index], lengthUnit, outputUnit);
        }

        if (xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical && width > 0)
        {
            const auto column = index % static_cast<std::size_t>(width);
            const double value = yOffset + static_cast<double>(column) * yColumnStep + static_cast<double>(y) * yScale;
            return convertGraphicsLength(value, lengthUnit, outputUnit);
        }
        const double value = yOffset + static_cast<double>(y) * yScale;
        return convertGraphicsLength(value, lengthUnit, outputUnit);
    }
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

/** Why a frame cannot hold @p range, or null. A frame that passes can also be stored in every file. */
[[nodiscard]] inline const char* payloadProblem(const RangeFrame& range) noexcept
{
    if (range.width <= 0 || range.height <= 0) return "width and height must be positive";
    const auto width = static_cast<std::size_t>(range.width);
    const auto height = static_cast<std::size_t>(range.height);
    if (height > (std::numeric_limits<std::size_t>::max)() / 3U / width) return "the grid is too large";
    const std::size_t samples = width * height;
    if (range.zValues.size() != samples) return "Z needs width * height samples";
    const auto fits = [samples](const auto& channel, const std::size_t values = 1U) {
        return channel.empty() || channel.size() == samples * values;
    };
    if (!fits(range.xValues) || !fits(range.yValues) || range.xValues.empty() != range.yValues.empty())
        return "X and Y need width * height samples each, or none";
    if (!fits(range.validMask) || !fits(range.intensityValidMask) || !fits(range.confidenceValidMask)
        || !fits(range.intensity) || !fits(range.confidence) || !fits(range.rangeRaw) || !fits(range.intensityRaw)
        || !fits(range.confidenceRaw) || !fits(range.rgb, 3U))
        return "an optional channel does not have width * height samples";
    if (!isKnown(range.lengthUnit)) return "the length unit is unknown";
    if (static_cast<unsigned>(range.xyCoordinateMode) > static_cast<unsigned>(RangeFrameXYCoordinateMode::AffinePhysical))
        return "the X/Y coordinate mode is unknown";
    if (range.xyCoordinateMode == RangeFrameXYCoordinateMode::ExplicitXY && range.xValues.empty())
        return "explicit X/Y coordinates are missing";
    if (range.xyCoordinateMode != RangeFrameXYCoordinateMode::ExplicitXY && !range.xValues.empty())
        return "X and Y values need the ExplicitXY coordinate mode";
    if (!isKnown(range.rangeField) || !isKnown(range.intensityField) || !isKnown(range.confidenceField))
        return "a field descriptor has an unknown domain or sample kind";
    for (const double value :
         {range.xScale, range.yScale, range.zScale, range.xOffset, range.yOffset, range.zOffset})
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
