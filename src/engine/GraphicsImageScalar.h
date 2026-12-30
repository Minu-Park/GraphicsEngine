#pragma once

#include "data/GraphicsImageReader.h"

/** @file GraphicsImageScalar.h
 * @brief Exact scalar reads shared by display, hover, and analysis.
 */
#include <GraphicsEngine/GraphicsFrame.h>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

/** @brief Bits of the numbers that keep the value of single samples which Mono16 cannot hold: 32, 64, or 0 for others. */
[[nodiscard]] inline int graphicsImageWideScalarBits(const GraphicsImageLayout& info) noexcept
{
    if (!info.scalar || (info.type == GraphicsSampleType::Unsigned && info.componentBits <= 16)) return 0;
    return info.componentBits <= 32 ? 32 : 64;
}

/** @brief Bits of the integer or floating-point TIFF container for a native scalar image, or 0 if others use the rendered path. */
[[nodiscard]] inline int graphicsImageNativeScalarBits(const GraphicsImageLayout& info) noexcept
{
    if (!info.scalar || (info.type == GraphicsSampleType::Unsigned && info.componentBits <= 16)) return 0;
    if (info.type == GraphicsSampleType::Float) return info.componentBits > 32 ? 64 : 32;
    if (info.type != GraphicsSampleType::Signed && info.type != GraphicsSampleType::Unsigned) return 0;
    return info.componentBits <= 8 ? 8 : info.componentBits <= 16 ? 16 : info.componentBits <= 32 ? 32 : 64;
}

[[nodiscard]] inline bool graphicsImageHasScalar(const GraphicsImageLayout& info) noexcept
{
    return info.scalar;
}

/** @brief Reports readable scalar grids eligible for exact full-resolution Surface geometry. */
[[nodiscard]] inline bool graphicsImageCanFormSurface(const GraphicsImageReader& image) noexcept
{
    return graphicsImageHasScalar(image.info) && image.isValid()
        && image.width >= 2 && image.height >= 2;
}

/** @brief Reads the stored scalar code or float value exactly, including padded rows. */
[[nodiscard]] inline double graphicsImageScalarAt(const GraphicsImageReader& image, int x, int y) noexcept
{
    if (!image.isValid() || x < 0 || y < 0 || x >= image.width || y >= image.height)
        return std::numeric_limits<double>::quiet_NaN();
    double value = std::numeric_limits<double>::quiet_NaN();
    image.visitScalar([&](const auto& values) { value = values(x, y); });
    return value;
}

/** @brief Computes the finite source range; no finite samples yield NaN endpoints. */
[[nodiscard]] inline std::pair<double, double> graphicsImageScalarRange(const GraphicsImageReader& image) noexcept
{
    double low = std::numeric_limits<double>::infinity(), high = -low;
    image.visitScalar([&](const auto& values) {
        double minimum = low, maximum = high;
        for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
            const double value = values(x, y);
            if (std::isfinite(value)) { minimum = std::min(minimum, value); maximum = std::max(maximum, value); }
        }
        low = minimum;
        high = maximum;
    });
    if (!std::isfinite(low)) low = high = std::numeric_limits<double>::quiet_NaN();
    return {low, high};
}
