#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <algorithm>
#include <cmath>

namespace GraphicsCpu::detail {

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

// Calls callback(index, x, y). The coordinates are two numbers and not a struct: if the compiler does not inline the
// call, a struct of two int is written in two halves and read as one word, and x64 processors stall on that.
template<class Callback>
void visitLine(const SampledLine& sampled, Callback&& callback)
{
    const auto& line = sampled.line;
    const int dx = line.x2 - line.x1, dy = line.y2 - line.y1;
    for (int i = 0; i < sampled.count; ++i) {
        const double t = sampled.count == 1 ? 0.0 : static_cast<double>(i) / (sampled.count - 1);
        callback(i, static_cast<int>(std::round(line.x1 + dx * t)),
                 static_cast<int>(std::round(line.y1 + dy * t)));
    }
}

struct PixelPathDistance
{
    int previousX = 0, previousY = 0;
    double distance = 0.0;

    double append(int i, int x, int y) noexcept
    {
        // Steps are at most a few pixels long, so squares are exact. std::hypot() would be a call in the sampling loop.
        const double dx = static_cast<double>(x - previousX), dy = static_cast<double>(y - previousY);
        if (i > 0) distance += std::sqrt(dx * dx + dy * dy);
        previousX = x;
        previousY = y;
        return distance;
    }
};

} // namespace GraphicsCpu::detail
