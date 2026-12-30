#pragma once

#include "data/GraphicsImageReader.h"

#include "data/GraphicsCpuProcessing.h"

#include <cstdint>
#include <optional>

namespace GraphicsCpu {

struct BayerDecodeOptions
{
    /** Source pixel rectangle; nullopt means the entire source. An explicit rectangle must fit. */
    std::optional<ImageRect> region;
    /** Both zero keep the region's size. Otherwise both must be positive. */
    int outputWidth = 0;
    int outputHeight = 0;
    /** Red, green, blue are bits 0, 1, 2. Omitted channels are zero; no alpha. */
    std::uint8_t rgbMask = 0x07;
};

/**
 * Decode the declared Bayer CFA (RG, GR, GB or BG) to retained RGB8 in the caller's context.
 * Bayer8/16 and Bayer10/12/14 packed or word-aligned encodings are accepted. Packed fields
 * are LSB-first. Words are little-endian with the declared significance. For 10/12/14-bit
 * data, use declared word alignment only if a row fits all its words; a shorter valid
 * row stays packed, as in the existing display path. No transfer curve,
 * white balance or color profile is applied. High-depth codes are reduced to their high
 * eight bits; this is not a raw-frame replacement.
 *
 * At scale >= 0.5 in both axes, interpolate within the source using its original CFA phase,
 * including neighbors outside the requested rectangle. Below that threshold on either axis,
 * use the legacy 2x2 cell preview. Input is not altered, the allocation is independent, and
 * invalid requests publish nothing. The result uses a tight RGB8 row stride.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsImageHandle> demosaicBayer(
    GraphicsFrameContext& context, const GraphicsImageReader& source,
    BayerDecodeOptions options = {});

} // namespace GraphicsCpu
