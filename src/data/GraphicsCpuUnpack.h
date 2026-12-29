#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <optional>
#include <string_view>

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
 * The result is a code container for measurement or processing, not a
 * display conversion. RGB48/RGBA64 describe the 16-bit storage of each
 * component, not its original code range: RGB24 white stores 255 in each
 * component, not 65535. Original RGB component depth is not carried in
 * the result. To preview these codes, retain the source format and map
 * its component range (including alpha, if present) to the display range.
 * A renderer that assumes full-range 16-bit color can display the raw
 * result as dark or black.
 *
 * Codes of 10, 12 and 14 bits are read as `packing` of the source says.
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

/** Tests the same described source rows that the corresponding projection consumes. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveLowBitMonoView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveContinuousBinaryView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveConfidence1pView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveConfidence1View(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveContinuousHighBitMonoView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveContinuousBayerView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveConfidenceView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveConfidence32fView(const GraphicsSampleComponent&) noexcept;
/** Exact Confidence identity provides a standalone role; do not relabel a
 * separately reported conflicting content category. */
[[nodiscard]] inline constexpr bool hasConfidence32fContent(GraphicsContentKind content) noexcept
{
    return content == GraphicsContentKind::Unspecified || content == GraphicsContentKind::Confidence;
}
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveC16DiagnosticView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveShortCoordinateCodeView(const GraphicsSampleComponent&) noexcept;
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveC32fDiagnosticView(const GraphicsSampleComponent&) noexcept;

/** Only an explicitly reported semantic role, not the coordinate ID itself,
 * identifies a coordinate C source as Range code vs Disparity code. */
[[nodiscard]] inline constexpr bool hasC16DiagnosticContent(GraphicsContentKind content) noexcept
{
    return content == GraphicsContentKind::Range || content == GraphicsContentKind::Disparity;
}
[[nodiscard]] GRAPHICSENGINECPU_EXPORT bool canDeriveSignedMonoView(const GraphicsSampleComponent&) noexcept;

/** Explicitly projects a qualified PFNC Mono2p or Mono4p original with
 * byte-strided line packing or a complete explicitly LSB-first image-continuous
 * sequence into the existing LE Mono16 code container. The original source
 * component stays immutable and the new image records its provenance and
 * measured source depth. The Viewer invokes this only for explicit eligible GFD Open.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveLowBitMonoView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Project a complete explicitly LSB-first image-continuous PFNC Mono1p
 * original into the existing row-packed Binary image. The measured codes
 * remain 0/1, separately from black/white presentation. Preserve original
 * source bytes/provenance and applicable same-grid coverage; existing
 * line-padded Binary aliases do not require this projection.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveContinuousBinaryView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Project a complete explicitly LSB-first PFNC Confidence1p original,
 * whether line-padded or image-continuous, into the existing Binary code
 * image with Confidence content. This does not infer association with a
 * Range or change other measured data or coverage from a zero code.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveConfidence1pView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

[[nodiscard]] inline constexpr std::optional<std::uint8_t> confidence1MeasuredBit(
    const std::uint16_t numericCode) noexcept
{
    // Confidence1 defines only the two unpacked numeric code values. Do not
    // manufacture a confidence measurement from a different scalar value.
    if (numericCode > 1U) return std::nullopt;
    return static_cast<std::uint8_t>(numericCode);
}

/** Complete byte-strided PFNC Confidence1 has one unpacked, LSB-aligned
 * confidence bit in each byte. Use the same native Binary code presentation
 * as Confidence1p, without changing the original unpacked source bytes.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveConfidence1View(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Explicitly project complete image-continuous, explicitly LSB-first PFNC
 * Mono10p, Mono12p or Mono14p into the existing LE Mono16 code container.
 * Line-padded source aliases are unchanged. Preserves the measured depth,
 * original bytes/provenance, and applicable same-grid coverage metadata.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveContinuousHighBitMonoView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Explicitly project a complete, explicitly LSB-first image-continuous
 * standard packed 10-, 12- or 14-bit Bayer source into its existing
 * same-phase little-endian low-bit-word Bayer image. Preserves original
 * measured CFA codes, lineage and applicable same-grid coverage; no native
 * line-padded alias or demosaic policy change.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveContinuousBayerView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Explicit diagnostic view of a qualified PFNC Confidence8 or Confidence16
 * original, using the existing unsigned LE Mono16 code container. The
 * derived descriptor has the Confidence content kind: never attach this
 * independent raster to a Range or infer missing measurement coverage.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveConfidenceView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Keep complete native-order PFNC Confidence32f IEEE words in a separate
 * existing Mono32Float image with explicit Confidence content. No
 * normalization, Range association, or new source alias is inferred. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveConfidence32fView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** A qualified little-endian Coord3D_C16 grid with explicit Range or
 * Disparity source content produces a standalone unsigned code image, not
 * calibrated Range geometry. Unknown role stays original-source-only. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveC16DiagnosticView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Complete byte-strided C8 or explicitly LSB-packed C10p/C12p with an
 * explicit Range/Disparity role. Retain exact codes in the existing
 * Mono16 measured-depth diagnostic, with no physical interpretation. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveShortCoordinateCodeView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Complete explicitly native IEEE binary32 C32f with a reported
 * Range/Disparity code role. Retain the exact values in an independent
 * Mono32Float diagnostic; no calibrated Range or source alias is inferred. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveC32fDiagnosticView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

/** Explicitly project a qualified PFNC Mono8s original into the existing
 * native-endian Mono32Signed code container, preserving signed code values,
 * original source identity, and measured depth of eight bits.
 */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsFrame> deriveSignedMonoView(
    GraphicsFrameContext&, const GraphicsFrame&, std::string_view sourceId, std::string_view imageId);

} // namespace GraphicsCpu
