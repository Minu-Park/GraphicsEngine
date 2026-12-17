#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <cstdint>
#include <optional>

namespace GraphicsCpu {

struct ColorDecodeOptions
{
    /** An in-bounds source rectangle. Null means the full image. */
    std::optional<ImageRect> region;
    /** Both zero preserve the source rectangle's size, otherwise both must be positive. */
    int outputWidth = 0;
    int outputHeight = 0;
    /** RGB bits 0, 1 and 2. Omitted channels are zeroed; alpha is unaffected. */
    std::uint8_t rgbMask = 0x07;
};

/**
 * Decodes BiColor RGBG, GRGB, BGRG or GBGR (8/10/12-bit) to tight RGB24.
 * Packed fields are LSB-first and complete declared words are little-endian.
 * Short valid packed rows retain their legacy interpretation. Missing colors
 * use the truncated mean of the clamped 3x3 source neighborhood after reducing
 * samples to eight bits, or the center if that color is absent. Cropping does
 * not change the source phase or discard its interpolation neighbors.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsImage> decodeBiColor(
    GraphicsFrameContext&, const GraphicsImage&, ColorDecodeOptions = {});

/**
 * Decodes full-range Y0/Cb/Y1/Cr or Cb/Y0/Cr/Y1 bytes to tight RGBA32 (alpha
 * always 255), using the legacy fixed-point matrix, rounding and saturation.
 * The source width is even; an odd crop origin or width can read its original
 * enclosing chroma pair. There is no chroma resampling or range expansion.
 *
 * Both decoders sample floor(output position * source extent / output extent)
 * within the selected rectangle. Output owns a separate allocation from the
 * caller's context, leaves the source untouched, and preserves frameSequence.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsImage> decodeYcbcr422(
    GraphicsFrameContext&, const GraphicsImage&, ColorDecodeOptions = {});

} // namespace GraphicsCpu
