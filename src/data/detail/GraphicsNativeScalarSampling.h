#pragma once

#include "engine/GraphicsImageScalar.h"

namespace GraphicsCpu::detail {

// The caller validates the image/format and samples only in-bounds pixels.
// Unlike decoded display values, native Mono16 is stored little-endian and
// its complete word is significant regardless of the declared code depth.
[[nodiscard]] inline double nativeScalarValueAt(const GraphicsImage& image, int x, int y) noexcept
{
    if (graphicsImageHasWideScalar(image.pixelFormat)) return graphicsImageScalarAt(image, x, y);
    const auto* row = image.data() + static_cast<std::size_t>(y) * image.stride;
    if (image.pixelFormat == GraphicsImagePixelFormat::Mono8) return row[x];
    const auto* pixel = row + static_cast<std::size_t>(x) * 2U;
    return static_cast<double>(pixel[0] | (static_cast<unsigned>(pixel[1]) << 8U));
}

} // namespace GraphicsCpu::detail
