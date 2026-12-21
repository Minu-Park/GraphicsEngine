#pragma once

/**
 * @file GraphicsData.h
 * @brief Defines sensor-independent RangeFrame and PointCloudData buffer models.
 *
 * This is the engine input data layer used to avoid exposing SDK, VTK, or PCL
 * types in the public rendering API.
 */

#include "engine/GraphicsSpan.h"
#include "graphics/data/MeasurementField.h"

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
 * renderer or VtkViewWidget.
 * `lengthUnit` identifies the adapter-native unit; render paths convert to
 * their required coordinate unit explicitly and numeric presentation may
 * select millimeters or micrometers.
 */
/** Identifies the source length unit of RangeFrame geometry and samples. */
enum class GraphicsLengthUnit : std::uint8_t
{
    Millimeter,
    Micrometer,
    Nanometer,
    Unspecified
};

/** Selects the unit used for numeric measurement presentation. */
enum class GraphicsLengthDisplayUnit : std::uint8_t
{
    Automatic,
    Millimeter,
    Micrometer,
    Nanometer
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

[[nodiscard]] constexpr GraphicsLengthUnit resolveGraphicsLengthUnit(
    const GraphicsLengthDisplayUnit displayUnit,
    const GraphicsLengthUnit sourceUnit) noexcept
{
    // An unspecified source carries no unit at all. Keep it unitless so every
    // presentation path shows bare numbers instead of re-labelling them as mm
    // or rescaling them into the selected display unit.
    if (sourceUnit == GraphicsLengthUnit::Unspecified) return GraphicsLengthUnit::Unspecified;

    switch (displayUnit)
    {
    case GraphicsLengthDisplayUnit::Automatic:
        break;
    case GraphicsLengthDisplayUnit::Millimeter:
        return GraphicsLengthUnit::Millimeter;
    case GraphicsLengthDisplayUnit::Micrometer:
        return GraphicsLengthUnit::Micrometer;
    case GraphicsLengthDisplayUnit::Nanometer:
        return GraphicsLengthUnit::Nanometer;
    }

    return sourceUnit;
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
    /** Uncalibrated image grid; X/Y are pixel indices. */
    PixelGrid,
    /** Uniform X/Y calibration described by scale and offset. */
    UniformPhysical,
    /** Per-sample X/Y coordinates supplied by the producer. */
    ExplicitXY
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
    // PixelGrid: X/Y are pixel indices and xScale is unused. Z remains physical.
    RangeFrameXYCoordinateMode xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;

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
     * @brief Validates buffer sizes against width and height.
     *
     * @return
     * Returns true when zValues and all optional buffers have valid sizes.
     */
    [[nodiscard]] bool isValid() const
    {
        if (width <= 0 || height <= 0)
        {
            return false;
        }

        const auto unsignedWidth = static_cast<std::size_t>(width);
        const auto unsignedHeight = static_cast<std::size_t>(height);
        if (unsignedHeight > (std::numeric_limits<std::size_t>::max)() / unsignedWidth)
        {
            return false;
        }
        const std::size_t expected = unsignedWidth * unsignedHeight;
        if (zValues.size() != expected)
        {
            return false;
        }

        if (!validMask.empty() && validMask.size() != expected)
        {
            return false;
        }

        if ((!intensityValidMask.empty() && intensityValidMask.size() != expected)
            || (!confidenceValidMask.empty() && confidenceValidMask.size() != expected))
        {
            return false;
        }

        if (!xValues.empty() && xValues.size() != expected)
        {
            return false;
        }

        if (!yValues.empty() && yValues.size() != expected)
        {
            return false;
        }

        if (xValues.empty() != yValues.empty())
        {
            return false;
        }

        if (!intensity.empty() && intensity.size() != expected)
        {
            return false;
        }

        if (!confidence.empty() && confidence.size() != expected)
        {
            return false;
        }

        if ((!rangeRaw.empty() && rangeRaw.size() != expected)
            || (!intensityRaw.empty() && intensityRaw.size() != expected)
            || (!confidenceRaw.empty() && confidenceRaw.size() != expected))
        {
            return false;
        }

        if (!rgb.empty()
            && (expected > (std::numeric_limits<std::size_t>::max)() / 3U
                || rgb.size() != expected * 3U))
        {
            return false;
        }

        return true;
    }

    /** True when Surface3D/world X/Y must use column/row indices. */
    [[nodiscard]] bool usesPixelGridXY() const noexcept
    {
        return xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid
            && xValues.empty() && yValues.empty();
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

    /** True when X/Y are physical coordinates rather than pixel indices. */
    [[nodiscard]] bool hasPhysicalXY() const noexcept
    {
        if (xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid)
        {
            return false;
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

    [[nodiscard]] bool isValid() const
    {
        if (xyz.empty() || (xyz.size() % 3U) != 0U)
        {
            return false;
        }

        const std::size_t pointCount = xyz.size() / 3U;
        if (!rgb.empty() && rgb.size() != pointCount * 3U)
        {
            return false;
        }

        for (const ScalarField& field : scalarFields)
        {
            if (!field.isValidFor(pointCount))
            {
                return false;
            }
        }

        return true;
    }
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

    [[nodiscard]] bool isValid() const
    {
        if (xyz.empty() || (xyz.size() % 3U) != 0U)
        {
            return false;
        }

        if (triangles.empty() || (triangles.size() % 3U) != 0U)
        {
            return false;
        }

        const std::size_t pointCount = xyz.size() / 3U;
        if (!scalars.empty() && scalars.size() != pointCount)
        {
            return false;
        }

        if (!rgb.empty() && rgb.size() != pointCount * 3U)
        {
            return false;
        }

        for (const ScalarField& field : scalarFields)
        {
            if (!field.isValidFor(pointCount))
            {
                return false;
            }
        }

        for (const std::uint32_t index : triangles)
        {
            if (static_cast<std::size_t>(index) >= pointCount)
            {
                return false;
            }
        }

        return true;
    }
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
