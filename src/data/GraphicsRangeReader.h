#pragma once

/**
 * @file GraphicsRangeReader.h
 * @brief A Range opened for one operation: its fields, and where its samples are in X and Y.
 */

#include "GraphicsResourceHandle.h"
#include "RangeFrameChannel.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

/**
 * X and Y, or a distance in X and Y.
 *
 * This and GraphicsRangePosition are plain numbers on purpose: MSVC keeps those in registers, but writes a std::array
 * or a std::optional to memory for each sample, which makes a loop several times slower.
 */
struct GraphicsRangeXY
{
    double x = std::numeric_limits<double>::quiet_NaN();
    double y = std::numeric_limits<double>::quiet_NaN();

    /** False if there is no such place; X and Y are NaN then. */
    [[nodiscard]] explicit operator bool() const noexcept { return x == x && y == y; }
};

/** Where the 3D views place a sample, in millimeters. */
struct GraphicsRangePosition
{
    double x = 0.0;
    double y = 0.0;
    double height = std::numeric_limits<double>::quiet_NaN();

    /** False for a sample that the 3D views do not show; the height is NaN then, and X and Y mean nothing. */
    [[nodiscard]] explicit operator bool() const noexcept { return height == height; }
    [[nodiscard]] std::array<double, 3> xyz() const noexcept { return {x, y, height}; }
};

/** The color of a sample as a screen shows it: black, and false, if a part of it is missing. */
struct GraphicsColorBytes
{
    std::uint8_t red = 0U;
    std::uint8_t green = 0U;
    std::uint8_t blue = 0U;
    bool valid = false;

    [[nodiscard]] explicit operator bool() const noexcept { return valid; }
};

/** Three channels opened as colors. Integers use the whole range of their bits, and floating-point colors 0 to 1. */
class GraphicsColorReader final
{
public:
    GraphicsColorReader() noexcept = default;
    GraphicsColorReader(const GraphicsFrame& frame, const GraphicsColorField& field)
        : m_parts{frame.read(field.red), frame.read(field.green), frame.read(field.blue)}
    {
        for (std::size_t part = 0U; part < m_parts.size(); ++part)
        {
            const auto& channel = m_parts[part].channel();
            m_scales[part] = channel.type == GraphicsSampleType::Float
                ? 255.0 : 255.0 / (std::ldexp(1.0, channel.bits) - 1.0);
        }
        const auto red = m_parts[0].view<std::uint8_t>();
        const auto green = m_parts[1].view<std::uint8_t>();
        const auto blue = m_parts[2].view<std::uint8_t>();
        if (red && green && blue) m_bytes = {*red, *green, *blue};
    }

    /** Whether the colors can be read. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_parts[0] && m_parts[1] && m_parts[2]; }

    [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE GraphicsColorBytes at(const int column, const int row) const noexcept
    {
        if (m_bytes[2].data != nullptr)
            return {m_bytes[0](column, row), m_bytes[1](column, row), m_bytes[2](column, row), true};
        return converted(column, row);
    }

    [[nodiscard]] const GraphicsChannelReader& samples(const std::size_t part) const noexcept { return m_parts[part]; }

private:
    [[nodiscard]] GraphicsColorBytes converted(const int column, const int row) const noexcept
    {
        std::array<std::uint8_t, 3> bytes{};
        for (std::size_t part = 0U; part < m_parts.size(); ++part)
        {
            const double value = m_parts[part].value(column, row).value_or(std::numeric_limits<double>::quiet_NaN())
                * m_scales[part];
            if (value != value) return {};
            bytes[part] = static_cast<std::uint8_t>((value < 0.0 ? 0.0 : value > 255.0 ? 255.0 : value) + 0.5);
        }
        return {bytes[0], bytes[1], bytes[2], true};
    }

    std::array<GraphicsChannelReader, 3> m_parts;
    std::array<double, 3> m_scales{};
    /** The channels directly, if all of them are bytes. */
    std::array<GraphicsChannelView<std::uint8_t>, 3> m_bytes{};
};

/**
 * @brief The values of a Range, whatever their storage is.
 *
 * Like its fields it keeps the memory of the frame, so open it for one operation and do not store it. Opening resolves
 * the storage: do it once before a loop, not for each sample.
 */
class GraphicsRangeReader final
{
public:
    GraphicsRangeReader() noexcept = default;

    /** Reads the Range of a handle with the samples of its frame. */
    explicit GraphicsRangeReader(const GraphicsRangeHandle& handle)
    {
        if (!handle) return;
        const RangeFrame& range = *handle;
        const GraphicsFrame& frame = handle.frame();
        const auto open = [&frame](const GraphicsField& field) {
            return field ? frame.read(field) : GraphicsFieldReader();
        };
        m_z = open(range.z);
        m_x = open(range.x);
        m_y = open(range.y);
        m_problem = graphics_frame_detail::payloadProblem(range);
        if (m_problem == nullptr) m_problem = m_z.problem();
        if (m_problem == nullptr && range.x) m_problem = m_x.problem();
        if (m_problem == nullptr && range.y) m_problem = m_y.problem();
        if (m_problem != nullptr) return;
        m_width = range.width;
        m_height = range.height;
        m_unit = range.lengthUnit;
        m_physicalXY = range.hasPhysicalXY();
        // Only numbers without calibration and validity are X and Y directly.
        const auto numbers = [](const GraphicsField& field, const GraphicsFieldReader& reader) {
            const bool plain = field.scale == 1.0 && field.offset == 0.0 && !field.invalidValue && !field.validity;
            return (plain ? reader.samples().view<float>() : std::nullopt).value_or(GraphicsChannelView<float>{});
        };
        m_grid = {range.xyCoordinateMode != RangeFrameXYCoordinateMode::ExplicitXY,
                  range.xOffset, range.yOffset, range.xScale, range.yColumnStep, range.xRowStep, range.yScale,
                  numbers(range.x, m_x), numbers(range.y, m_y)};
        m_intensity = open(range.intensity);
        m_confidence = open(range.confidence);
        m_scalars.reserve(range.scalarFields.size());
        for (const ScalarField& scalar : range.scalarFields) m_scalars.push_back({scalar.name, open(scalar.values)});
        if (range.color) m_color = GraphicsColorReader(frame, range.color);
    }

    /** Whether the Range can be read. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_problem == nullptr; }
    /** Why the Range cannot be read, or null. */
    [[nodiscard]] const char* problem() const noexcept { return m_problem; }

    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_height; }
    [[nodiscard]] GraphicsLengthUnit lengthUnit() const noexcept { return m_unit; }

    /** The samples of a field in the unit of the Range. A field that the Range does not have cannot be read. */
    [[nodiscard]] const GraphicsFieldReader& field(const RangeFrameChannel& channel) const noexcept
    {
        switch (channel.kind())
        {
        case RangeFrameChannel::Range: return m_z;
        case RangeFrameChannel::Intensity: return m_intensity;
        case RangeFrameChannel::Confidence: return m_confidence;
        case RangeFrameChannel::Scalar: break;
        }
        for (const NamedField& scalar : m_scalars)
            if (scalar.name == channel.name()) return scalar.reader;
        return m_none;
    }

    /** The colors. They cannot be read if the Range has none. */
    [[nodiscard]] const GraphicsColorReader& color() const noexcept { return m_color; }

    /** The value of one sample; heights are in `unit`. Nothing for an invalid sample and outside the Range. */
    [[nodiscard]] std::optional<double> value(const RangeFrameChannel& channel, const int column, const int row,
                                              const GraphicsLengthUnit unit) const noexcept
    {
        const auto stored = field(channel).physical(column, row);
        if (!stored || channel != RangeFrameChannel::Range) return stored;
        return convertGraphicsLength(*stored, m_unit, unit);
    }

    /**
     * Calls `body` once with a function `values(column, row)`; heights are in `unit` and an invalid sample is NaN. The
     * rules of GraphicsChannelReader::visit() apply, but a field that the Range does not have reads as invalid.
     *
     * Keep what the loop accumulates in local variables of `body`. In a variable outside of it, every sample would
     * wait for the memory of the previous one.
     */
    template <typename Body>
    void visit(const RangeFrameChannel& channel, const GraphicsLengthUnit unit, Body&& body) const
    {
        const auto& samples = field(channel);
        if (m_problem != nullptr) return;
        if (!samples) body([](int, int) noexcept { return std::numeric_limits<double>::quiet_NaN(); });
        else if (channel != RangeFrameChannel::Range || m_unit == unit) samples.visit(body);
        else
            samples.visit([&](const auto& values) {
                body([&values, from = m_unit, unit](const int column, const int row) noexcept {
                    return convertGraphicsLength(values(column, row), from, unit);
                });
            });
    }

    /** Whether X and Y are lengths. Otherwise they are the column and the row. */
    [[nodiscard]] bool hasPhysicalXY() const noexcept { return m_physicalXY; }
    /** Whether a step of one column or one row is the same everywhere, so that stepXY() applies. */
    [[nodiscard]] bool hasEvenXY() const noexcept
    {
        return m_physicalXY && m_grid.even;
    }

    /** X and Y in `unit`. Nothing without physical coordinates, for one that is not finite, and outside the Range. */
    [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE GraphicsRangeXY physicalXY(const int column, const int row,
                                                                          const GraphicsLengthUnit unit) const noexcept
    {
        if (!m_physicalXY || column < 0 || row < 0 || column >= m_width || row >= m_height) return {};
        auto [x, y] = storedXY(m_grid, column, row);
        x = convertGraphicsLength(x, m_unit, unit);
        y = convertGraphicsLength(y, m_unit, unit);
        if (!graphics_channel_detail::isFinite(x) || !graphics_channel_detail::isFinite(y)) return {};
        return {x, y};
    }

    /**
     * Without physical coordinates X and Y are the column and the row. Nothing for a sample without a valid height and
     * place, or beyond the numbers that a GPU can draw.
     */
    [[nodiscard]] GraphicsRangePosition position(const int column, const int row) const noexcept
    {
        const auto height = m_z.physical(column, row);
        return height ? placement()(column, row, *height) : GraphicsRangePosition{};
    }

    /**
     * Calls `body` once with a function `positions(column, row)` that returns the same as position(), for loops over
     * many samples. The rules of visit() apply.
     */
    template <typename Body>
    void visitPositions(Body&& body) const
    {
        m_z.visitAs<float, std::uint16_t>([&](const auto& heights) {
            body(Positions<std::decay_t<decltype(heights)>>{placement(), heights});
        });
    }

    /** Distance in X and Y of an even grid, without the rounding of absolute coordinates. */
    [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE GraphicsRangeXY stepXY(const double columns, const double rows,
                                                                      const GraphicsLengthUnit unit) const noexcept
    {
        return {convertGraphicsLength(columns * m_grid.columnX + rows * m_grid.rowX, m_unit, unit),
                convertGraphicsLength(columns * m_grid.columnY + rows * m_grid.rowY, m_unit, unit)};
    }

private:
    struct NamedField
    {
        std::string_view name;
        GraphicsFieldReader reader;
    };

    /** Where the samples are in X and Y, in the unit of the Range. */
    struct Grid
    {
        /** Whether the steps apply. Otherwise each sample has its own X and Y. */
        bool even = true;
        double originX = 0.0;
        double originY = 0.0;
        double columnX = 1.0;
        double columnY = 0.0;
        double rowX = 0.0;
        double rowY = 1.0;
        /** X and Y of each sample directly, if they are plain numbers. Two field readers for each sample are slow. */
        GraphicsChannelView<float> xFloats;
        GraphicsChannelView<float> yFloats;
    };

    /** Puts a height at the X and Y of its sample. A copy in local variables lets a loop keep it in registers. */
    struct Placement
    {
        const GraphicsRangeReader* range;
        Grid grid;
        double toMillimeters;
        /** For X and Y, which do not have a unit without physical coordinates. */
        double toMillimetersXY;

        /** `height` is in the unit of the Range, or NaN. */
        [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE GraphicsRangePosition operator()(const int column, const int row,
                                                                                    double height) const noexcept
        {
            auto [x, y] = range->storedXY(grid, column, row);
            x *= toMillimetersXY;
            y *= toMillimetersXY;
            height *= toMillimeters;
            // A GPU draws numbers of type float. The difference is zero for a finite one, and NaN for all others.
            const auto drawnX = static_cast<float>(x);
            const auto drawnY = static_cast<float>(y);
            const auto drawnHeight = static_cast<float>(height);
            const bool valid = (drawnX - drawnX) + (drawnY - drawnY) + (drawnHeight - drawnHeight) == 0.0F;
            return {x, y, valid ? height : std::numeric_limits<double>::quiet_NaN()};
        }
    };

    template <typename Heights>
    struct Positions
    {
        Placement place;
        Heights heights;

        [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE GraphicsRangePosition operator()(const int column,
                                                                                    const int row) const noexcept
        {
            return place(column, row, heights(column, row));
        }
    };

    [[nodiscard]] Placement placement() const noexcept
    {
        const double toMillimeters = convertGraphicsLength(1.0, m_unit, GraphicsLengthUnit::Millimeter);
        return {this, m_grid, toMillimeters, m_physicalXY ? toMillimeters : 1.0};
    }

    /** X and Y in the unit of the Range. `grid` is m_grid or a copy of it in local variables. */
    [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE GraphicsRangeXY storedXY(const Grid& grid, const int column,
                                                                        const int row) const noexcept
    {
        if (grid.even)
            return {grid.originX + column * grid.columnX + row * grid.rowX,
                    grid.originY + column * grid.columnY + row * grid.rowY};
        if (grid.xFloats.data != nullptr && grid.yFloats.data != nullptr)
            return {grid.xFloats(column, row), grid.yFloats(column, row)};
        constexpr double kNone = std::numeric_limits<double>::quiet_NaN();
        return {m_x.physical(column, row).value_or(kNone), m_y.physical(column, row).value_or(kNone)};
    }

    const char* m_problem = "no Range was opened";
    int m_width = 0;
    int m_height = 0;
    GraphicsLengthUnit m_unit = GraphicsLengthUnit::Unspecified;
    bool m_physicalXY = false;
    Grid m_grid;
    GraphicsFieldReader m_z;
    GraphicsFieldReader m_x;
    GraphicsFieldReader m_y;
    GraphicsFieldReader m_intensity;
    GraphicsFieldReader m_confidence;
    std::vector<NamedField> m_scalars;
    /** For a field that the Range does not have. */
    GraphicsFieldReader m_none;
    GraphicsColorReader m_color;
};
