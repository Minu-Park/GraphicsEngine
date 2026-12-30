#pragma once

/**
 * @file GraphicsPointReader.h
 * @brief The points of a cloud or a surface, and the triangles of a surface, opened for one operation.
 */

#include "GraphicsRangeReader.h"
#include "GraphicsResourceHandle.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>

/** Whether `float` holds every value of a field without rounding. */
[[nodiscard]] inline bool graphicsValuesFitFloat(const GraphicsField& field, const GraphicsFieldReader& reader) noexcept
{
    const GraphicsChannel& channel = reader.samples().channel();
    return field.scale == 1.0 && field.offset == 0.0
        && channel.bits <= (channel.type == GraphicsSampleType::Float ? 32U : 24U);
}

/** The coordinates of one point. Plain numbers, for the reason that GraphicsRangeXY has. */
struct GraphicsPointPosition
{
    double x = std::numeric_limits<double>::quiet_NaN();
    double y = std::numeric_limits<double>::quiet_NaN();
    double z = std::numeric_limits<double>::quiet_NaN();

    /** Whether all of them are valid. An invalid one is not finite. */
    [[nodiscard]] explicit operator bool() const noexcept { return (x - x) + (y - y) + (z - z) == 0.0; }
    [[nodiscard]] std::array<double, 3> xyz() const noexcept { return {x, y, z}; }
};

/**
 * @brief The values at the points of a cloud or a surface, whatever their storage is.
 *
 * Like GraphicsRangeReader it keeps the memory of the frame: open it once for an operation and do not store it.
 */
class GraphicsPointReader final
{
public:
    GraphicsPointReader() noexcept = default;

    /** Reads points of `frame`. */
    GraphicsPointReader(const GraphicsFrame& frame, const GraphicsPointSet& points)
        : m_axes{frame.read(points.x), frame.read(points.y), frame.read(points.z)}
        , m_problem(graphics_frame_detail::pointProblem(points))
    {
        for (const auto& axis : m_axes)
            if (m_problem == nullptr) m_problem = axis.problem();
        if (m_problem != nullptr) return;
        m_count = points.pointCount;
        m_unit = points.lengthUnit;
        if (points.color) m_color = GraphicsColorReader(frame, points.color);
        m_plain = isPlain(points.x) && isPlain(points.y) && isPlain(points.z);
        m_fitFloat = graphicsValuesFitFloat(points.x, m_axes[0]) && graphicsValuesFitFloat(points.y, m_axes[1])
            && graphicsValuesFitFloat(points.z, m_axes[2]);
    }

    template <typename Payload>
    explicit GraphicsPointReader(const GraphicsResourceHandle<Payload>& handle)
    {
        if (handle) *this = GraphicsPointReader(handle.frame(), *handle);
    }

    /** Whether the points can be read. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_problem == nullptr; }
    /** Why the points cannot be read, or null. */
    [[nodiscard]] const char* problem() const noexcept { return m_problem; }

    [[nodiscard]] std::size_t count() const noexcept { return m_count; }
    [[nodiscard]] GraphicsLengthUnit lengthUnit() const noexcept { return m_unit; }

    /** Whether `float` holds every coordinate without rounding. */
    [[nodiscard]] bool fitFloat() const noexcept { return m_fitFloat; }

    /** X, Y or Z. */
    [[nodiscard]] const GraphicsFieldReader& axis(const std::size_t index) const noexcept { return m_axes[index]; }
    /** The colors. They cannot be read if the points have none. */
    [[nodiscard]] const GraphicsColorReader& color() const noexcept { return m_color; }

    /** The coordinates in the unit of the points; an invalid one is NaN. */
    [[nodiscard]] GraphicsPointPosition position(const std::size_t point) const noexcept
    {
        if (point >= m_count) return {};
        constexpr double kNone = std::numeric_limits<double>::quiet_NaN();
        const int column = static_cast<int>(point);
        return {m_axes[0].physical(column, 0).value_or(kNone), m_axes[1].physical(column, 0).value_or(kNone),
                m_axes[2].physical(column, 0).value_or(kNone)};
    }

    /**
     * Calls `body` once with a function `positions(point)` that returns the same as position(), for loops over many
     * points. The rules of GraphicsRangeReader::visit() apply.
     */
    template <typename Body>
    void visitPositions(Body&& body) const
    {
        if (m_problem != nullptr) return;
        if (visitPlain<float>(body) || visitPlain<double>(body)) return;
        body([this](const std::size_t point) noexcept { return position(point); });
    }

private:
    template <typename T>
    struct PlainPositions
    {
        GraphicsChannelView<T> x;
        GraphicsChannelView<T> y;
        GraphicsChannelView<T> z;

        [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE GraphicsPointPosition operator()(const std::size_t point) const noexcept
        {
            const int column = static_cast<int>(point);
            return {static_cast<double>(x(column, 0)), static_cast<double>(y(column, 0)), static_cast<double>(z(column, 0))};
        }
    };

    /** Whether the stored numbers are the coordinates. */
    [[nodiscard]] static bool isPlain(const GraphicsField& field) noexcept
    {
        return field.scale == 1.0 && field.offset == 0.0 && !field.invalidValue && !field.validity;
    }

    template <typename T, typename Body>
    [[nodiscard]] bool visitPlain(Body& body) const
    {
        if (!m_plain) return false;
        const auto x = m_axes[0].samples().view<T>();
        const auto y = m_axes[1].samples().view<T>();
        const auto z = m_axes[2].samples().view<T>();
        if (!x || !y || !z) return false;
        body(PlainPositions<T>{*x, *y, *z});
        return true;
    }

    std::array<GraphicsFieldReader, 3> m_axes;
    GraphicsColorReader m_color;
    std::size_t m_count = 0U;
    GraphicsLengthUnit m_unit = GraphicsLengthUnit::Unspecified;
    bool m_plain = false;
    bool m_fitFloat = false;
    const char* m_problem = "no points were opened";
};

/** @brief The triangles of a surface as indices of its points. For one operation, like GraphicsPointReader. */
class GraphicsTriangleReader final
{
public:
    GraphicsTriangleReader() noexcept = default;

    explicit GraphicsTriangleReader(const GraphicsSurfaceHandle& surface)
    {
        if (!surface || !surface->isValid()) return;
        m_corners = surface.frame().read(surface->triangles);
        if (!m_corners) return;
        m_count = surface->triangleCount;
        m_indices = m_corners.view<std::uint32_t>().value_or(GraphicsChannelView<std::uint32_t>{});
    }

    [[nodiscard]] explicit operator bool() const noexcept { return m_count != 0U; }
    [[nodiscard]] std::size_t count() const noexcept { return m_count; }

    /** The points of one triangle. A published surface only names points that exist. */
    [[nodiscard]] GRAPHICSENGINE_SAMPLE_INLINE std::array<std::uint32_t, 3> operator[](const std::size_t triangle) const noexcept
    {
        const int row = static_cast<int>(triangle);
        if (m_indices.data != nullptr) return {m_indices(0, row), m_indices(1, row), m_indices(2, row)};
        return {converted(0, row), converted(1, row), converted(2, row)};
    }

private:
    [[nodiscard]] std::uint32_t converted(const int corner, const int row) const noexcept
    {
        return static_cast<std::uint32_t>(m_corners.value(corner, row).value_or(0.0));
    }

    GraphicsChannelReader m_corners;
    /** The corners directly, if they are ordinary 32-bit numbers. */
    GraphicsChannelView<std::uint32_t> m_indices{};
    std::size_t m_count = 0U;
};
