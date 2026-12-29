#pragma once

/**
 * @file GraphicsRangeReader.h
 * @brief A Range opened for one operation: its fields, and where its samples are in X and Y.
 */

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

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

    explicit GraphicsRangeReader(const RangeFrame& range)
        : m_problem(graphics_frame_detail::payloadProblem(range))
    {
        if (m_problem != nullptr) return;
        m_width = range.width;
        m_height = range.height;
        m_unit = range.lengthUnit;
        m_mode = range.xyCoordinateMode;
        m_physicalXY = range.hasPhysicalXY();
        m_columnStep = {range.xScale, range.yColumnStep};
        m_rowStep = {range.xRowStep, range.yScale};
        m_origin = {range.xOffset, range.yOffset};
        m_z = open(range.zValues, range.validMask, range.zScale, range.zOffset);
        m_x = open(range.xValues, {});
        m_y = open(range.yValues, {});
        m_xFloats = m_x.samples().view<float>().value_or(GraphicsChannelView<float>{});
        m_yFloats = m_y.samples().view<float>().value_or(GraphicsChannelView<float>{});
        m_intensity = openAuxiliary(range.intensity, range.intensityRaw, range.intensityValidMask);
        m_confidence = openAuxiliary(range.confidence, range.confidenceRaw, range.confidenceValidMask);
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
        return m_physicalXY && m_mode != RangeFrameXYCoordinateMode::ExplicitXY;
    }

    /** X and Y in `unit`. Nothing without physical coordinates, for one that is not finite, and outside the Range. */
    [[nodiscard]] std::optional<std::array<double, 2>> physicalXY(const int column, const int row,
                                                                  const GraphicsLengthUnit unit) const noexcept
    {
        if (!m_physicalXY || column < 0 || row < 0 || column >= m_width || row >= m_height) return std::nullopt;
        std::array<double, 2> result{};
        if (m_mode == RangeFrameXYCoordinateMode::ExplicitXY)
        {
            if (m_xFloats.data != nullptr && m_yFloats.data != nullptr)
                result = {double{m_xFloats(column, row)}, double{m_yFloats(column, row)}};
            else
            {
                const auto x = m_x.physical(column, row);
                const auto y = m_y.physical(column, row);
                if (!x || !y) return std::nullopt;
                result = {*x, *y};
            }
        }
        else
            for (std::size_t axis = 0U; axis < 2U; ++axis)
                result[axis] = m_origin[axis] + column * m_columnStep[axis] + row * m_rowStep[axis];
        for (double& value : result)
        {
            value = convertGraphicsLength(value, m_unit, unit);
            if (!graphics_channel_detail::isFinite(value)) return std::nullopt;
        }
        return result;
    }

    /**
     * Where the 3D views place a sample, in millimeters; without physical coordinates X and Y are the column and the
     * row. Nothing for a sample without a valid height and position, or beyond the numbers that a GPU can draw.
     */
    [[nodiscard]] std::optional<std::array<double, 3>> position(const int column, const int row) const noexcept
    {
        const auto height = m_z.physical(column, row);
        if (!height) return std::nullopt;
        const auto result = placement()(column, row, *height);
        return hasPosition(result) ? std::optional(result) : std::nullopt;
    }

    /**
     * Calls `body` once with a function `positions(column, row)` for loops over many samples. It returns the same as
     * position(), but a sample without a position does not pass hasPosition(). The rules of visit() apply.
     */
    template <typename Body>
    void visitPositions(Body&& body) const
    {
        m_z.visitAs<float, std::uint16_t>([&](const auto& heights) {
            body([place = placement(), heights](const int column, const int row) noexcept {
                return place(column, row, heights(column, row));
            });
        });
    }

    [[nodiscard]] static bool hasPosition(const std::array<double, 3>& position) noexcept
    {
        return position[2] == position[2];
    }

    /** Distance in X and Y of an even grid, without the rounding of absolute coordinates. */
    [[nodiscard]] std::array<double, 2> stepXY(const double columns, const double rows,
                                               const GraphicsLengthUnit unit) const noexcept
    {
        return {convertGraphicsLength(columns * m_columnStep[0] + rows * m_rowStep[0], m_unit, unit),
                convertGraphicsLength(columns * m_columnStep[1] + rows * m_rowStep[1], m_unit, unit)};
    }

private:
    /** Puts a height at the X and Y of its sample. A copy in local variables lets a loop keep it in registers. */
    struct Placement
    {
        std::array<double, 2> origin;
        std::array<double, 2> columnStep;
        std::array<double, 2> rowStep;
        double toMillimeters;
        /** For X and Y, which do not have a unit without physical coordinates. */
        double toMillimetersXY;
        bool even;
        GraphicsChannelView<float> xFloats;
        GraphicsChannelView<float> yFloats;
        const GraphicsFieldReader* x;
        const GraphicsFieldReader* y;

        /** `height` is in the unit of the Range. The result has a NaN height if there is no position. */
        [[nodiscard]] std::array<double, 3> operator()(const int column, const int row, const double height) const noexcept
        {
            constexpr double kNone = std::numeric_limits<double>::quiet_NaN();
            std::array<double, 3> result{};
            if (even)
                for (std::size_t axis = 0U; axis < 2U; ++axis)
                    result[axis] = origin[axis] + column * columnStep[axis] + row * rowStep[axis];
            else if (xFloats.data != nullptr && yFloats.data != nullptr)
                result = {double{xFloats(column, row)}, double{yFloats(column, row)}, 0.0};
            else result = {x->physical(column, row).value_or(kNone), y->physical(column, row).value_or(kNone), 0.0};
            result = {result[0] * toMillimetersXY, result[1] * toMillimetersXY, height * toMillimeters};
            // A GPU draws numbers of type float. The difference is zero for a finite one, and NaN for all others.
            const auto difference = [](const double value) {
                const auto drawn = static_cast<float>(value);
                return drawn - drawn;
            };
            const bool valid = difference(result[0]) + difference(result[1]) + difference(result[2]) == 0.0F;
            result[2] = valid ? result[2] : kNone;
            return result;
        }
    };

    [[nodiscard]] Placement placement() const noexcept
    {
        const double toMillimeters = convertGraphicsLength(1.0, m_unit, GraphicsLengthUnit::Millimeter);
        return {m_origin, m_columnStep, m_rowStep, toMillimeters, m_physicalXY ? toMillimeters : 1.0,
                m_mode != RangeFrameXYCoordinateMode::ExplicitXY, m_xFloats, m_yFloats, &m_x, &m_y};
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
    RangeFrameXYCoordinateMode m_mode = RangeFrameXYCoordinateMode::PixelGrid;
    bool m_physicalXY = false;
    /** X and Y of the first sample, and their change for one column and one row. */
    std::array<double, 2> m_origin{};
    std::array<double, 2> m_columnStep{};
    std::array<double, 2> m_rowStep{};
    GraphicsFieldReader m_z;
    GraphicsFieldReader m_x;
    GraphicsFieldReader m_y;
    /** X and Y directly, if they are plain numbers. Two field readers for each position are slow. */
    GraphicsChannelView<float> m_xFloats;
    GraphicsChannelView<float> m_yFloats;
    GraphicsFieldReader m_intensity;
    GraphicsFieldReader m_confidence;
};
