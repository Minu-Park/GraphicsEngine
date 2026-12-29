#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <cstdint>
#include <optional>
#include <string_view>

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
 * A pixel has green and, in turn along the row, red or blue. The missing color
 * is the truncated mean of its left and right neighbor after reducing samples
 * to eight bits, or green in an image of one column. Cropping does not change
 * the source phase or discard its interpolation neighbors.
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

/** Qualifies the exact original planar layout without allocating or reading sample codes. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveRgbPlanarView(
    const GraphicsSampleComponent&) noexcept;

/** Explicitly project one declared PFNC RGB8/10/12/16_Planar component into
 * the corresponding RGB24, RGB10/12 low-bit or RGB48 image in a revised frame.
 * Multi-byte samples require explicitly declared little-endian words. Original plane spans and capture facts remain
 * unchanged; the derived image references the whole source component.
 * This private GE operation does not automatically run at presentation ingress.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveRgbPlanarView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Qualifies either exact two-plane PFNC YCbCr420_8 semiplanar order. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveYcbcr420View(const GraphicsSampleComponent&) noexcept;

/** Explicitly project the full-resolution Y and half-resolution Cb/Cr pair
 * planes (CbCr or CrCb) into a derived YCbCr422_8 image, associating co-sited chroma across
 * the two rows of each logical group. No original code conversion, alias or
 * new source format is claimed; both source spans and capture facts remain.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveYcbcr420View(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Qualifies either exact generic PFNC YCbCr422_8 semiplanar order. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveYcbcr422SemiplanarView(
    const GraphicsSampleComponent&) noexcept;

/** Project separate full-height Y and ordered CbCr/CrCb planes into the existing
 * YCbCr422_8 code view, without vertical replication or changed original codes. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveYcbcr422SemiplanarView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Qualifies the exact BGR aligned layout used by the projection below. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveBgrAlignedView(const GraphicsSampleComponent&) noexcept;

/** Explicitly project a qualified PFNC BGR8a32 source into BGR24.
 * The fourth alignment byte is not alpha; the original source is retained
 * with its actual bytes, stride, metadata and whole-component provenance.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveBgrAlignedView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Exactly described complete line-padded generic PFNC YCbCr411_8 or
 * YCbCr411_8_CbYYCrYY, not limited-range or a legacy format. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveYcbcr411View(const GraphicsSampleComponent&) noexcept;

/** Project complete four-column groups into the existing generic YCbCr422_8
 * display-code image. Each associated original chroma pair is repeated for
 * the two presentation pairs. Original bytes/identity and provenance are
 * separate; this is not a byte alias or new independent chroma measurement.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveYcbcr411View(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Qualifies an explicitly declared complete line-padded PFNC RGB10p32. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveRgb10p32View(const GraphicsSampleComponent&) noexcept;

/** Project three original 10-bit RGB codes into separate little-endian low-bit
 * words. Pixel alignment bits and row padding remain in the unchanged original
 * source; this is not the densely packed RGB10p layout or a storage alias.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveRgb10p32View(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Separate full-scale RGB presentation for exact standard 8-bit YCbCr
 *  444 and limited BT.601/709 422/411 identities with complete byte rows.
 *  Original Y/Cb/Cr stays on the source; RGB is derived color only. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveYcbcrRgbPresentation(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveYcbcrRgbPresentation(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

} // namespace GraphicsCpu
