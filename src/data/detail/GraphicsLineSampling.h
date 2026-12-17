#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <algorithm>
#include <cmath>

namespace GraphicsCpu::detail {

struct PixelPoint { int x = 0, y = 0; };
struct SampledLine { PixelLine line; int count = 0; };
struct ProfileLine { PixelLine reported; SampledLine sampled; };

[[nodiscard]] inline PixelLine visibleLine(PixelLine line, int width, int height) noexcept
{
    if (line.x1 == line.x2 && line.y1 == line.y2)
    {
        const int center = (height - 1) / 2;
        return {0, center, width - 1, center};
    }
    return {std::clamp(line.x1, 0, width - 1), std::clamp(line.y1, 0, height - 1),
            std::clamp(line.x2, 0, width - 1), std::clamp(line.y2, 0, height - 1)};
}

[[nodiscard]] inline SampledLine sampledLine(PixelLine requested, int width, int height) noexcept
{
    if (width <= 0 || height <= 0) return {};
    const auto line = visibleLine(requested, width, height);
    return {line, (std::max)(std::abs(line.x2 - line.x1), std::abs(line.y2 - line.y1)) + 1};
}

[[nodiscard]] inline ProfileLine profileLine(PixelLine requested, int width, int height) noexcept
{
    if (width <= 0 || height <= 0) return {};
    const auto reported = visibleLine(requested, width, height);
    // The profile rounds the clamped endpoints. If they collapse, the
    // sampler falls back to the center row but the reported ends do not.
    return {reported, sampledLine(reported, width, height)};
}

template<class Callback>
void visitLine(const SampledLine& sampled, Callback&& callback)
{
    const auto& line = sampled.line;
    const int dx = line.x2 - line.x1, dy = line.y2 - line.y1;
    for (int i = 0; i < sampled.count; ++i) {
        const double t = sampled.count == 1 ? 0.0 : static_cast<double>(i) / (sampled.count - 1);
        callback(i, PixelPoint{static_cast<int>(std::round(line.x1 + dx * t)),
                                static_cast<int>(std::round(line.y1 + dy * t))});
    }
}

struct PixelPathDistance
{
    PixelPoint previous{};
    double distance = 0.0;

    double append(int i, PixelPoint point) noexcept
    {
        if (i > 0) distance += std::hypot(static_cast<double>(point.x - previous.x),
                                          static_cast<double>(point.y - previous.y));
        previous = point;
        return distance;
    }
};

} // namespace GraphicsCpu::detail
