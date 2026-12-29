#pragma once

#include "data/GraphicsImageReader.h"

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
 * Decodes BiColor RGBG, GRGB, BGRG or GBGR (8/10/12-bit) to tight RGB8.
 * Packed fields are LSB-first and complete declared words are little-endian.
 * A pixel has green and, in turn along the row, red or blue. The missing color
 * is the truncated mean of its left and right neighbor after reducing samples
 * to eight bits, or green in an image of one column. Cropping does not change
 * the source phase or discard its interpolation neighbors.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsImageHandle> decodeBiColor(
    GraphicsFrameContext&, const GraphicsImageReader&, ColorDecodeOptions = {});

/**
 * Decodes full-range Y0/Cb/Y1/Cr or Cb/Y0/Cr/Y1 bytes to tight RGBa8 (alpha
 * always 255), using the legacy fixed-point matrix, rounding and saturation.
 * The source width is even; an odd crop origin or width can read its original
 * enclosing chroma pair. There is no chroma resampling or range expansion.
 *
 * Both decoders sample floor(output position * source extent / output extent)
 * within the selected rectangle. Output owns a separate allocation from the
 * caller's context and leaves the source untouched.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsImageHandle> decodeYcbcr422(
    GraphicsFrameContext&, const GraphicsImageReader&, ColorDecodeOptions = {});

} // namespace GraphicsCpu
