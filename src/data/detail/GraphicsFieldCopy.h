#pragma once

/**
 * @file GraphicsFieldCopy.h
 * @brief Copies the samples of a field to other places, for a resource that is derived from another one.
 */

#include "data/GraphicsResourceAssembly.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

/**
 * @brief The stored numbers of one channel in the order that the caller wants.
 *
 * The copy has the smallest ordinary type that holds every number, which is the original type unless that is packed. A
 * missing sample is NaN, or zero among integers.
 *
 * reserve(), write() and seal() come one after the other. Different places can be written at the same time.
 */
class GraphicsChannelCopy final
{
public:
    GraphicsChannelCopy() noexcept = default;
    explicit GraphicsChannelCopy(GraphicsChannelReader source) noexcept : m_source(std::move(source)) {}

    [[nodiscard]] const GraphicsChannelReader& source() const noexcept { return m_source; }

    [[nodiscard]] GraphicsFrameError reserve(GraphicsFrameAssembler& builder, const std::size_t count)
    {
        const GraphicsChannel& channel = m_source.channel();
        if (channel.type == GraphicsSampleType::Float)
            return channel.bits > 32U ? open<double>(builder, count) : open<float>(builder, count);
        const bool isSigned = channel.type == GraphicsSampleType::Signed;
        if (channel.bits <= 8U) return isSigned ? open<std::int8_t>(builder, count) : open<std::uint8_t>(builder, count);
        if (channel.bits <= 16U) return isSigned ? open<std::int16_t>(builder, count) : open<std::uint16_t>(builder, count);
        if (channel.bits <= 32U) return isSigned ? open<std::int32_t>(builder, count) : open<std::uint32_t>(builder, count);
        return isSigned ? open<std::int64_t>(builder, count) : open<std::uint64_t>(builder, count);
    }

    /** Writes the samples in `columns` of a row to the places `first`, `first + 1` and so on. */
    void write(const int* const columns, const int row, const std::size_t first, const std::size_t count) const
    {
        std::visit([&](const auto& samples) { copy(samples, columns, row, first, count); }, m_samples);
    }

    void seal(GraphicsFrameAssembler& builder)
    {
        std::visit([&](auto& samples) { close(builder, samples); }, m_samples);
    }

    void addTo(GraphicsResourceSamples& target, const GraphicsChannelRole role, GraphicsChannelRef& reference) const
    {
        std::visit([&](const auto& samples) { add(samples, target, role, reference); }, m_samples);
    }

private:
    template <typename T>
    struct Samples
    {
        GraphicsWriteRegion<T> memory;
        GraphicsSpan<T> sealed;
    };

    template <typename T>
    [[nodiscard]] GraphicsFrameError open(GraphicsFrameAssembler& builder, const std::size_t count)
    {
        auto reserved = builder.reserve<T>(count);
        if (!reserved) return reserved.error();
        m_samples = Samples<T>{std::move(reserved).value(), {}};
        return GraphicsFrameError::NoError;
    }

    void copy(const std::monostate&, const int*, int, std::size_t, std::size_t) const {}
    template <typename T>
    void copy(const Samples<T>& samples, const int* const columns, const int row, const std::size_t first,
              const std::size_t count) const
    {
        T* const target = samples.memory.data() + first;
        if (const auto stored = m_source.view<T>())
            for (std::size_t i = 0U; i < count; ++i) target[i] = (*stored)(columns[i], row);
        else
            for (std::size_t i = 0U; i < count; ++i) target[i] = number<T>(columns[i], row);
    }

    template <typename T>
    [[nodiscard]] T number(const int column, const int row) const noexcept
    {
        if constexpr (std::is_floating_point_v<T>)
            return static_cast<T>(m_source.value(column, row).value_or(std::numeric_limits<double>::quiet_NaN()));
        else if (m_source.hasWideIntegers())
            return m_source.exactValue(column, row).value_or(GraphicsNumber()).template as<T>().value_or(T{});
        else
            return static_cast<T>(m_source.value(column, row).value_or(0.0));
    }

    static void close(GraphicsFrameAssembler&, std::monostate&) {}
    template <typename T>
    static void close(GraphicsFrameAssembler& builder, Samples<T>& samples)
    {
        samples.sealed = builder.seal(std::move(samples.memory));
    }

    void add(const std::monostate&, GraphicsResourceSamples&, GraphicsChannelRole, GraphicsChannelRef&) const {}
    template <typename T>
    void add(const Samples<T>& samples, GraphicsResourceSamples& target, const GraphicsChannelRole role,
             GraphicsChannelRef& reference) const
    {
        GraphicsChannel channel = m_source.channel();
        channel.role = role;
        target.addCopy(samples.sealed, channel, reference);
    }

    GraphicsChannelReader m_source;
    std::variant<std::monostate, Samples<std::uint8_t>, Samples<std::int8_t>, Samples<std::uint16_t>, Samples<std::int16_t>,
                 Samples<std::uint32_t>, Samples<std::int32_t>, Samples<std::uint64_t>, Samples<std::int64_t>, Samples<float>,
                 Samples<double>>
        m_samples;
};

/**
 * @brief The same for a field. The copy has the calibration, the invalid value and the validity of the original.
 *
 * Integers have no number for a missing sample, so such a sample becomes invalid through the validity channel.
 */
class GraphicsFieldCopy final
{
public:
    GraphicsFieldCopy() = default;
    GraphicsFieldCopy(const GraphicsFrame& frame, const GraphicsField& field)
        : m_field(field)
        , m_reader(frame.read(field))
        , m_samples(m_reader.samples())
        , m_hasGaps(!m_reader.samples().isComplete() && m_reader.samples().channel().type != GraphicsSampleType::Float)
    {
        if (field.validity) m_validity = frame.read(field.validity);
        if (m_validity) m_marks = m_validity.view<std::uint8_t>().value_or(GraphicsChannelView<std::uint8_t>{});
    }

    /** Whether the original can be read. */
    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(m_reader); }
    [[nodiscard]] const GraphicsFieldReader& reader() const noexcept { return m_reader; }

    [[nodiscard]] GraphicsFrameError reserve(GraphicsFrameAssembler& builder, const std::size_t count)
    {
        if (const auto error = m_samples.reserve(builder, count); error != GraphicsFrameError::NoError) return error;
        if (!m_field.validity && !m_hasGaps) return GraphicsFrameError::NoError;
        auto reserved = builder.reserve<std::uint8_t>(count);
        if (!reserved) return reserved.error();
        m_mask = std::move(reserved).value();
        return GraphicsFrameError::NoError;
    }

    void write(const int* const columns, const int row, const std::size_t first, const std::size_t count) const
    {
        m_samples.write(columns, row, first, count);
        if (!m_mask.isOpen()) return;
        std::uint8_t* const target = m_mask.data() + first;
        if (m_marks.data != nullptr && !m_hasGaps)
            for (std::size_t i = 0U; i < count; ++i) target[i] = m_marks(columns[i], row);
        else
            for (std::size_t i = 0U; i < count; ++i) target[i] = isMarkedValid(columns[i], row) ? 1U : 0U;
    }

    void seal(GraphicsFrameAssembler& builder)
    {
        m_samples.seal(builder);
        if (m_mask.isOpen()) m_sealedMask = builder.seal(std::move(m_mask));
    }

    void addTo(GraphicsResourceSamples& target, const GraphicsChannelRole role, GraphicsField& field) const
    {
        field = m_field;
        field.validity = {};
        m_samples.addTo(target, role, field.samples);
        if (!m_sealedMask.empty()) target.add(m_sealedMask, GraphicsChannelRole::Validity, field.validity);
    }

private:
    [[nodiscard]] bool isMarkedValid(const int column, const int row) const noexcept
    {
        if (m_hasGaps && !m_reader.samples().value(column, row)) return false;
        return !m_validity || graphics_channel_detail::isMarkedValid(m_validity, column, row);
    }

    GraphicsField m_field;
    GraphicsFieldReader m_reader;
    GraphicsChannelCopy m_samples;
    GraphicsChannelReader m_validity;
    /** The validity directly, if it is one byte for each sample. */
    GraphicsChannelView<std::uint8_t> m_marks{};
    bool m_hasGaps = false;
    GraphicsWriteRegion<std::uint8_t> m_mask;
    GraphicsSpan<std::uint8_t> m_sealedMask;
};

/** A Range that was made from the points of a complete grid, before it belongs to a frame. It has all they measured. */
struct GraphicsRestoredGrid
{
    /** Everything except the references to the samples. */
    RangeFrame range;
    std::optional<GraphicsFieldCopy> z;
    /** Only for ExplicitXY. */
    std::optional<GraphicsFieldCopy> x;
    std::optional<GraphicsFieldCopy> y;
    std::optional<GraphicsFieldCopy> intensity;
    std::optional<GraphicsFieldCopy> confidence;
    std::optional<GraphicsChannelCopy> red;
    std::optional<GraphicsChannelCopy> green;
    std::optional<GraphicsChannelCopy> blue;
    /** In the order of `range.scalarFields`. */
    std::vector<GraphicsFieldCopy> scalars;
};

inline void addGraphicsRange(GraphicsFrameAssembler& builder, const std::string_view id, GraphicsRestoredGrid grid,
                             const std::string_view displayName, const std::string_view groupId = {})
{
    using Role = GraphicsChannelRole;
    RangeFrame& range = grid.range;
    GraphicsResourceSamples samples(builder, id, groupId, range.width, range.height);
    const auto add = [&samples](const std::optional<GraphicsFieldCopy>& copied, const Role role, GraphicsField& field) {
        if (copied) copied->addTo(samples, role, field);
    };
    add(grid.z, Role::CoordinateC, range.z);
    add(grid.x, Role::CoordinateA, range.x);
    add(grid.y, Role::CoordinateB, range.y);
    add(grid.intensity, Role::Intensity, range.intensity);
    add(grid.confidence, Role::Confidence, range.confidence);
    if (grid.red) grid.red->addTo(samples, Role::Red, range.color.red);
    if (grid.green) grid.green->addTo(samples, Role::Green, range.color.green);
    if (grid.blue) grid.blue->addTo(samples, Role::Blue, range.color.blue);
    for (std::size_t index = 0U; index < grid.scalars.size(); ++index)
        grid.scalars[index].addTo(samples, Role::Unknown, range.scalarFields[index].values);
    builder.addRange(id, std::move(range), displayName, groupId);
}
