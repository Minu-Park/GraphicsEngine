#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <optional>

namespace GraphicsCpu {

struct UnpackImageOptions
{
    std::optional<ImageRect> region;
    int outputWidth = 0;
    int outputHeight = 0;
};

/**
 * Decode the source's exact integer codes into one new, immutable CPU image.
 *
 * Binary emits 0 or 1; Mono8/10/12/14/16 retains every stored code in LE
 * Mono16. Standard RGB/BGR/RGBX emits canonical LE RGB48 (discard X), and
 * RGBA/BGRA emits LE RGBA64 (preserve unpremultiplied alpha). There is no
 * 8-bit quantization, tone mapping, CFA work or input/ingress mutation. Wide
 * 32-bit scalar, Bayer, BiColor, YCbCr, raw and compressed formats are not
 * part of this operation.
 *
 * Packed 10/12/14-bit codes use the existing least-significant-first bit
 * stream. A declared LSB/MSB word layout uses LE words when the original
 * full row fits them, otherwise the existing packed fallback applies.
 * Unpacked Mono16 preserves the complete word regardless of narrower source
 * metadata. Valid high-bit Mono source declarations (1 to 16 bits) are
 * retained as metadata only. Unknown layouts and non-addressable inputs are refused.
 *
 * nullopt selects the whole image; an explicit rectangle must be nonempty
 * and wholly in bounds. Both output dimensions zero mean natural ROI size;
 * otherwise both must be positive. Resizing uses nearest source coordinates
 * floor(outputIndex * sourceExtent / outputExtent) independently per axis.
 * ROI coordinates need no byte alignment. No clipping is implicit.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsImage> unpackImageCodes(
    GraphicsFrameContext& context, const GraphicsImage& source, UnpackImageOptions options = {});

} // namespace GraphicsCpu
