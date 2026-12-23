#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace graphics::detail
{
namespace
{
enum class Bayer8Channel { Red, Green, Blue };
using Bayer8Cell = std::array<Bayer8Channel, 4>;

// CFA phase at the source origin, read by index (row parity * 2 + column parity).
[[nodiscard]] constexpr Bayer8Cell bayer8Cell(GraphicsImageCfaPattern phase) noexcept
{
    using Phase = GraphicsImageCfaPattern;
    using Channel = Bayer8Channel;
    switch (phase)
    {
    case Phase::RG: return {Channel::Red, Channel::Green, Channel::Green, Channel::Blue};
    case Phase::GR: return {Channel::Green, Channel::Red, Channel::Blue, Channel::Green};
    case Phase::GB: return {Channel::Green, Channel::Blue, Channel::Red, Channel::Green};
    case Phase::BG: return {Channel::Blue, Channel::Green, Channel::Green, Channel::Red};
    // Preserve the Qt decoder's fallback for an out-of-domain phase.
    default: return {Channel::Blue, Channel::Blue, Channel::Red, Channel::Red};
    }
}

struct Bayer8Rows
{
    const std::uint8_t* source;
    std::size_t stride;
    int width;
    int height;
    Bayer8Cell cell;
};

// Internal full-width unscaled operation. The Qt caller validates the source
// extent and provides a distinct RGB888 destination of at least width*3 bytes.
// No allocations; the caller owns both the output stride and row scheduling.
inline void demosaicBayer8Row(const Bayer8Rows& in, const int y, std::uint8_t* const out) noexcept
{
    using Channel = Bayer8Channel;
    const auto channel = [&](const int x, const int row) noexcept
    {
        return in.cell[((row & 1) << 1) | (x & 1)];
    };
    const auto* const center = in.source + static_cast<std::size_t>(y) * in.stride;
    const auto edge = [&](const int x) noexcept
    {
        const auto own = channel(x, y);
        const auto sample = [&](const Channel requested) -> std::uint8_t
        {
            if (requested == own) return center[x];
            std::uint32_t count = 0, sum = 0;
            for (int dy = -1; dy <= 1; ++dy)
            {
                const int row = y + dy;
                if (row < 0 || row >= in.height) continue;
                const auto* const bytes = in.source + static_cast<std::size_t>(row) * in.stride;
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const int col = x + dx;
                    if (col < 0 || col >= in.width || channel(col, row) != requested) continue;
                    sum += bytes[col];
                    ++count;
                }
            }
            return count ? static_cast<std::uint8_t>((sum + count / 2U) / count) : std::uint8_t{0};
        };
        auto* const pixel = out + static_cast<std::size_t>(x) * 3U;
        pixel[0] = sample(Channel::Red);
        pixel[1] = sample(Channel::Green);
        pixel[2] = sample(Channel::Blue);
    };

    if (y == 0 || y == in.height - 1 || in.width < 3)
    {
        for (int x = 0; x < in.width; ++x) edge(x);
        return;
    }

    edge(0);
    edge(in.width - 1);
    const auto* const above = center - in.stride;
    const auto* const below = center + in.stride;
    for (int start = 2; start >= 1; --start)
    {
        if (start >= in.width - 1) continue;
        const Channel own = channel(start, y);
        if (own == Channel::Green)
        {
            const bool redRow = channel(start + 1, y) == Channel::Red;
            for (int x = start; x < in.width - 1; x += 2)
            {
                const auto horizontal = (std::uint32_t{center[x - 1]} + center[x + 1] + 1U) / 2U;
                const auto vertical = (std::uint32_t{above[x]} + below[x] + 1U) / 2U;
                auto* const pixel = out + static_cast<std::size_t>(x) * 3U;
                pixel[0] = static_cast<std::uint8_t>(redRow ? horizontal : vertical);
                pixel[1] = center[x];
                pixel[2] = static_cast<std::uint8_t>(redRow ? vertical : horizontal);
            }
        }
        else
        {
            for (int x = start; x < in.width - 1; x += 2)
            {
                const auto green = (std::uint32_t{center[x - 1]} + center[x + 1]
                                    + above[x] + below[x] + 2U) / 4U;
                const auto diagonal = (std::uint32_t{above[x - 1]} + above[x + 1]
                                       + below[x - 1] + below[x + 1] + 2U) / 4U;
                auto* const pixel = out + static_cast<std::size_t>(x) * 3U;
                pixel[0] = static_cast<std::uint8_t>(own == Channel::Red ? center[x] : diagonal);
                pixel[1] = static_cast<std::uint8_t>(green);
                pixel[2] = static_cast<std::uint8_t>(own == Channel::Blue ? center[x] : diagonal);
            }
        }
    }
}
} // namespace
} // namespace graphics::detail
