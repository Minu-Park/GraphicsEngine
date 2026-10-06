#pragma once

/** @file GraphicsImageScalar.h
 * @brief Exact scalar reads shared by display, hover, and analysis.
 */
#include "engine/GraphicsImage.h"
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

/** @brief Reports formats with a 32-bit scalar source domain. */
[[nodiscard]] inline bool graphicsImageHasWideScalar(const GraphicsImagePixelFormat format) noexcept
{
    return format == GraphicsImagePixelFormat::Mono32
        || format == GraphicsImagePixelFormat::Mono32Signed
        || format == GraphicsImagePixelFormat::Mono32Float;
}

/** @brief Reports unpacked single-channel formats with a native scalar domain. */
[[nodiscard]] inline bool graphicsImageHasScalar(const GraphicsImagePixelFormat format) noexcept
{
    return graphicsImageHasWideScalar(format) || format == GraphicsImagePixelFormat::Mono8
        || format == GraphicsImagePixelFormat::Mono16;
}

/** @brief Bounds scalar-image geometry to four million samples (under 512 MiB). */
[[nodiscard]] inline bool graphicsImageCanFormSurface(const GraphicsImage& image) noexcept
{
    return graphicsImageHasScalar(image.pixelFormat) && image.isValid()
        && image.width >= 2 && image.height >= 2
        && static_cast<std::size_t>(image.width) * image.height <= 4U * 1024U * 1024U;
}

/** @brief Reads the stored scalar code or float value exactly, including padded rows. */
[[nodiscard]] inline double graphicsImageScalarAt(const GraphicsImage& image, int x, int y) noexcept
{
    if (!graphicsImageHasScalar(image.pixelFormat) || !image.isValid()
        || x < 0 || y < 0 || x >= image.width || y >= image.height)
        return std::numeric_limits<double>::quiet_NaN();
    const unsigned bytes = image.pixelFormat == GraphicsImagePixelFormat::Mono8 ? 1U
        : image.pixelFormat == GraphicsImagePixelFormat::Mono16 ? 2U : 4U;
    const auto* pixel = image.data() + static_cast<std::size_t>(y) * image.stride
        + static_cast<std::size_t>(x) * bytes;
    if (bytes == 1U) return *pixel;
    if (bytes == 2U) {
        std::uint16_t value; std::memcpy(&value, pixel, sizeof(value)); return value;
    }
    if (image.pixelFormat == GraphicsImagePixelFormat::Mono32Float) {
        float value; std::memcpy(&value, pixel, sizeof(value)); return value;
    }
    if (image.pixelFormat == GraphicsImagePixelFormat::Mono32Signed) {
        std::int32_t value; std::memcpy(&value, pixel, sizeof(value)); return value;
    }
    std::uint32_t value; std::memcpy(&value, pixel, sizeof(value)); return value;
}

/** @brief Computes the finite source range; no finite samples yield NaN endpoints. */
[[nodiscard]] inline std::pair<double, double> graphicsImageScalarRange(const GraphicsImage& image) noexcept
{
    double low = std::numeric_limits<double>::infinity(), high = -low;
    if (image.isValid()) for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const double value = graphicsImageScalarAt(image, x, y);
        if (std::isfinite(value)) { low = std::min(low, value); high = std::max(high, value); }
    }
    if (!std::isfinite(low)) low = high = std::numeric_limits<double>::quiet_NaN();
    return {low, high};
}
