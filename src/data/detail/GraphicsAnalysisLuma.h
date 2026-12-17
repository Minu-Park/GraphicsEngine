#pragma once

namespace GraphicsCpu::detail
{
// Native and Qt-decoded measurements use the same weights at their own source scale.
[[nodiscard]] inline double bt601Luma(double red, double green, double blue) noexcept
{
    return (299.0 * red + 587.0 * green + 114.0 * blue) / 1000.0;
}
}
