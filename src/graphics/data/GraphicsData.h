#pragma once

/**
 * @file GraphicsData.h
 * @brief Defines sensor-independent RangeFrame and PointCloudData buffer models.
 *
 * This is the engine input data layer used to avoid exposing SDK, VTK, or PCL
 * types in the public rendering API.
 */

#include "graphics/data/MeasurementField.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

/**
 * @brief 범용 range/depth/height 프레임을 표현하는 공통 데이터 구조다.
 *
 * @details
 * 서로 다른 센서 포맷을 직접 렌더러에 넘기지 않고, 먼저 RangeFrame으로 정규화한 뒤
 * VtkViewWidget에 전달하는 것을 기본 원칙으로 한다.
 * `lengthUnit` identifies the adapter-native unit; render paths convert to
 * their required coordinate unit explicitly and numeric presentation may
 * select millimeters or micrometers.
 */
/** Identifies the physical unit used by RangeFrame geometry and samples. */
enum class GraphicsLengthUnit : std::uint8_t
{
    Millimeter,
    Micrometer,
    Nanometer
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
    if (sourceUnit == targetUnit)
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
    switch (displayUnit)
    {
    case GraphicsLengthDisplayUnit::Automatic:
        return sourceUnit;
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
    return unit == GraphicsLengthUnit::Nanometer
        ? "nm"
        : (unit == GraphicsLengthUnit::Micrometer ? "\xC2\xB5m" : "mm");
}

enum class RangeFrameXYCoordinateMode
{
    Physical,
    // Retained as a source-compatible alias for existing callers.
    PhysicalMillimeters = Physical,
    ImagePixels
};

struct RangeFrame
{
    int width = 0;
    int height = 0;

    GraphicsLengthUnit lengthUnit = GraphicsLengthUnit::Millimeter;

    double xScale = 1.0;
    double yScale = 1.0;
    double zScale = 1.0;

    double xOffset = 0.0;
    double yOffset = 0.0;
    double zOffset = 0.0;
    // ImagePixels is a renderable, uncalibrated grid. Z remains physical.
    RangeFrameXYCoordinateMode xyCoordinateMode = RangeFrameXYCoordinateMode::Physical;

    // Adapter-provided depth/range samples. worldZAt() is the canonical
    // physical Z domain consumed by Range2D and derived 3D views.
    std::vector<float> zValues;
    std::vector<float> xValues;
    std::vector<float> yValues;
    // Range/depth geometry validity mask. It is intentionally scoped to the
    // range field; auxiliary channel masks below are independent.
    std::vector<std::uint8_t> validMask;
    // Optional field-specific validity masks. Auxiliary channels must not be
    // rejected merely because the range/depth sample at the same pixel is
    // invalid; their own mask (or finite sample value) is authoritative.
    std::vector<std::uint8_t> intensityValidMask;
    std::vector<std::uint8_t> confidenceValidMask;
    std::vector<float> intensity;
    std::vector<float> confidence;
    // Optional unscaled sensor codes for Mono-style Range2D presentation.
    // Geometry, hover, analysis, and 3D rendering continue to use the float
    // values above; these samples only preserve a native integer view path.
    std::vector<std::uint16_t> rangeRaw;
    std::vector<std::uint16_t> intensityRaw;
    std::vector<std::uint16_t> confidenceRaw;
    std::vector<std::uint8_t> rgb;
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
     * @brief 내부 버퍼 크기와 width/height의 일관성을 점검한다.
     *
     * @return
     * 버퍼 크기가 width * height와 일치하고, 최소한 zValues가 존재하면 true를 반환한다.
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

    /**
     * @brief 지정한 좌표의 유효한 높이값을 반환한다.
     *
     * @param x
     * 프레임 내부 X 인덱스다. 범위는 0 이상 width 미만이어야 한다.
     *
     * @param y
     * 프레임 내부 Y 인덱스다. 범위는 0 이상 height 미만이어야 한다.
     *
     * @return
     * 좌표가 유효하고 validMask가 허용하는 경우 canonical physical Z를
     * 반환하고, 그렇지 않으면 quiet NaN을 반환한다.
     */
    [[nodiscard]] float valueAt(const int x, const int y) const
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

        return worldZAt(index);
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

        return validMask.empty() || (index < validMask.size() && validMask[index] != 0U);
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
    [[nodiscard]] static bool fieldSampleIsValid(const std::vector<std::uint8_t>& mask,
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
    [[nodiscard]] float worldZAt(const std::size_t index) const noexcept
    {
        // Preserve the historical canonical render-space result for callers
        // that do not need a presentation-specific unit.
        return worldZAt(index, GraphicsLengthUnit::Millimeter);
    }

    /** Returns the physical Z value converted to the requested unit. */
    [[nodiscard]] float worldZAt(const std::size_t index,
                                 const GraphicsLengthUnit outputUnit) const noexcept
    {
        if (index >= zValues.size())
        {
            return std::numeric_limits<float>::quiet_NaN();
        }

        const double value = zOffset + static_cast<double>(zValues[index]) * zScale;
        return static_cast<float>(convertGraphicsLength(value, lengthUnit, outputUnit));
    }

    /** Returns the physical X coordinate converted to the requested unit. */
    [[nodiscard]] float worldXAt(const std::size_t index,
                                 const int x,
                                 const GraphicsLengthUnit outputUnit) const noexcept
    {
        if (!xValues.empty())
        {
            if (index >= xValues.size())
            {
                return std::numeric_limits<float>::quiet_NaN();
            }
            return static_cast<float>(convertGraphicsLength(xValues[index], lengthUnit, outputUnit));
        }

        const double value = xOffset + static_cast<double>(x) * xScale;
        return static_cast<float>(convertGraphicsLength(value, lengthUnit, outputUnit));
    }

    /** Returns the physical Y coordinate converted to the requested unit. */
    [[nodiscard]] float worldYAt(const std::size_t index,
                                 const int y,
                                 const GraphicsLengthUnit outputUnit) const noexcept
    {
        if (!yValues.empty())
        {
            if (index >= yValues.size())
            {
                return std::numeric_limits<float>::quiet_NaN();
            }
            return static_cast<float>(convertGraphicsLength(yValues[index], lengthUnit, outputUnit));
        }

        const double value = yOffset + static_cast<double>(y) * yScale;
        return static_cast<float>(convertGraphicsLength(value, lengthUnit, outputUnit));
    }
};

/**
 * @brief 렌더러와 상위 엔진이 공유하는 공통 포인트클라우드 입력 구조다.
 *
 * @details
 * public API가 특정 외부 라이브러리 타입에 직접 의존하지 않도록 연속 버퍼 기반 구조로 유지한다.
 */
struct ScalarField
{
    std::string name;
    std::vector<float> values;
    /** Optional semantic metadata for the scalar field. */
    MeasurementFieldDescriptor descriptor;

    [[nodiscard]] bool isValidFor(const std::size_t pointCount) const noexcept
    {
        return !values.empty() && values.size() == pointCount;
    }
};

struct PointCloudData
{
    std::vector<float> xyz;
    std::vector<std::uint8_t> rgb;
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
 * @brief 외부 SDK 타입 없이 surface/mesh 리소스를 표현하는 공통 3D 구조다.
 *
 * @details
 * xyz는 point count * 3 float 배열이고, triangles는 3개 인덱스가 하나의 삼각형을 이룬다.
 * scalars/rgb는 선택 리소스이며 point count 기준 크기만 허용한다.
 */
struct SurfaceMeshData
{
    std::vector<float> xyz;
    std::vector<std::uint32_t> triangles;
    std::vector<float> scalars;
    std::vector<std::uint8_t> rgb;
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
