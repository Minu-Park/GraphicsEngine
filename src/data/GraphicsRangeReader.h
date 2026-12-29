#pragma once

/**
 * @file GraphicsRangeReader.h
 * @brief A Range opened for one operation: its fields, and where its samples are in X and Y.
 */

#include "GraphicsResourceHandle.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

// Loops over all samples of a Range call these functions, and MSVC does not always inline them there by itself.
#if defined(_MSC_VER)
#define GRAPHICSENGINE_SAMPLE_INLINE __forceinline
#else
#define GRAPHICSENGINE_SAMPLE_INLINE inline __attribute__((always_inline))
#endif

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

    explicit GraphicsRangeReader(const GraphicsRangeHandle& range)
        : GraphicsRangeReader(range ? GraphicsRangeReader(*range) : GraphicsRangeReader())
    {
    }

    /** Whether the Range can be read. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_problem == nullptr; }
    /** Why the Range cannot be read, or null. */
    [[nodiscard]] const char* problem() const noexcept { return m_problem; }

    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_height; }
    [[nodiscard]] GraphicsLengthUnit lengthUnit() const noexcept { return m_unit; }

    /** The samples of a field in the unit of the Range. A field that the Range does not have cannot be read. */
    [[nodiscard]] const GraphicsFieldReader& field(const RangeFrameChannel channel) const noexcept
    {
        return channel == RangeFrameChannel::Intensity ? m_intensity
            : channel == RangeFrameChannel::Confidence ? m_confidence
                                                       : m_z;
    }

    /** The value of one sample; heights are in `unit`. Nothing for an invalid sample and outside the Range. */
    [[nodiscard]] std::optional<double> value(const RangeFrameChannel channel, const int column, const int row,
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
    void visit(const RangeFrameChannel channel, const GraphicsLengthUnit unit, Body&& body) const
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
    explicit GraphicsRangeReader(const RangeFrame& range)
        : m_problem(graphics_frame_detail::payloadProblem(range))
    {
        if (m_problem != nullptr) return;
        m_width = range.width;
        m_height = range.height;
        m_unit = range.lengthUnit;
        m_physicalXY = range.hasPhysicalXY();
        m_z = open(range.zValues, range.validMask, range.zScale, range.zOffset);
        m_x = open(range.xValues, {});
        m_y = open(range.yValues, {});
        m_grid = {range.xyCoordinateMode != RangeFrameXYCoordinateMode::ExplicitXY,
                  range.xOffset, range.yOffset, range.xScale, range.yColumnStep, range.xRowStep, range.yScale,
                  m_x.samples().view<float>().value_or(GraphicsChannelView<float>{}),
                  m_y.samples().view<float>().value_or(GraphicsChannelView<float>{})};
        m_intensity = openAuxiliary(range.intensity, range.intensityRaw, range.intensityValidMask);
        m_confidence = openAuxiliary(range.confidence, range.confidenceRaw, range.confidenceValidMask);
    }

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
        /** X and Y of each sample directly, if they are plain numbers. Two field readers for each one are slow. */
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

    /** Opens samples of a Range that still holds them itself, row by row. */
    template <typename T>
    [[nodiscard]] GraphicsChannelReader openSamples(const GraphicsSpan<T>& samples) const
    {
        constexpr auto kBits = static_cast<std::uint8_t>(sizeof(T) * 8U);
        GraphicsSampleComponent component;
        component.partBytes.push_back(graphics_frame_detail::GraphicsFrameAssembler::asBytes(samples));
        GraphicsChannelLayout layout;
        layout.width = static_cast<std::uint64_t>(m_width);
        layout.height = static_cast<std::uint64_t>(m_height);
        GraphicsChannel channel;
        channel.type = std::is_floating_point_v<T> ? GraphicsSampleType::Float : GraphicsSampleType::Unsigned;
        channel.bits = kBits;
        GraphicsSamplePosition position;
        position.groupStepBits = kBits;
        position.bitRanges = {{0U, kBits}};
        position.rowStepBits = std::int64_t{m_width} * kBits;
        position.wordBits = kBits;
        position.byteOrder = graphics_channel_detail::littleEndianHost() ? GraphicsSampleByteOrder::LittleEndian
                                                                         : GraphicsSampleByteOrder::BigEndian;
        channel.position = std::move(position);
        layout.channels.push_back(std::move(channel));
        return {component, layout, 0U};
    }

    template <typename T>
    [[nodiscard]] GraphicsFieldReader open(const GraphicsSpan<T>& samples, const GraphicsSpan<std::uint8_t>& mask,
                                           const double scale = 1.0, const double offset = 0.0) const
    {
        if (samples.empty()) return {};
        GraphicsField field;
        field.scale = scale;
        field.offset = offset;
        if (mask.empty()) return {openSamples(samples), field};
        field.validity.emplace();
        return {openSamples(samples), field, openSamples(mask)};
    }

    /** A Range can hold an auxiliary field as numbers, as codes, or both; the numbers come first. */
    [[nodiscard]] GraphicsFieldReader openAuxiliary(const GraphicsSpan<float>& numbers,
                                                    const GraphicsSpan<std::uint16_t>& codes,
                                                    const GraphicsSpan<std::uint8_t>& mask) const
    {
        return numbers.empty() ? open(codes, mask) : open(numbers, mask);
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
};
