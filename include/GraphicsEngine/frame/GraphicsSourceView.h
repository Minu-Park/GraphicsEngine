#pragma once

/** @file GraphicsSourceView.h
 * @brief Exact, byte-compatible views from the canonical source layout to existing typed readers.
 * The PFNC identity registry remains the authority for standard codes. This
 * table only identifies interpretations the existing readers already support.
 */

#include "GraphicsFormatRegistry.h"
#include "GraphicsImageSource.h"
#include "GraphicsSampleComponent.h"

#include <limits>
#include <optional>
#include <string_view>

namespace graphics_frame_detail
{
enum class SourceViewKind { Image, RangeZFloat32 };
struct SourceViewShape
{
    SourceViewKind kind;
    int width;
    int height;
    int stride;
    std::size_t bytes;
    std::size_t alignment;
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;

    /** Raster views have an exact row-derived extent. A compressed view uses the actual source span length. */
    [[nodiscard]] bool matchesReadableBytes(const std::size_t readableBytes) const noexcept
    {
        return pixelFormat == GraphicsImagePixelFormat::Jpeg ? readableBytes != 0U : bytes == readableBytes;
    }
};

enum class SourceImageOrder { Bytes, LittleEndianWords, NativeWords, LsbPacked, GevPackedPairs };
struct SourceImageInterpretation
{
    std::string_view standardName;
    GraphicsImagePixelFormat pixelFormat;
    GraphicsImagePacking packing;
    SourceImageOrder order;
};

// The names here are keys from the exact standard registry (not producer
// labels or inferred bit widths). No new format identifier is defined.
inline constexpr SourceImageInterpretation kSourceImageViews[] = {
    // PFNC 2.5 §§6.3.1 and 6.7: default LSB-first bit sequence. Only
    // the explicitly byte-strided, line-padded layout aliases Binary.
    {"Mono1p", GraphicsImagePixelFormat::Binary, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"Mono8", GraphicsImagePixelFormat::Mono8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"Mono10", GraphicsImagePixelFormat::Mono10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"Mono12", GraphicsImagePixelFormat::Mono12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"Mono14", GraphicsImagePixelFormat::Mono14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"Mono16", GraphicsImagePixelFormat::Mono16, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    // These existing wide-scalar readers consume native 32-bit words.
    // PFNC 2.5 §§1.4,5 leaves byte order to the transport; the ID is
    // not sufficient to establish it.
    {"Mono32", GraphicsImagePixelFormat::Mono32, GraphicsImagePacking::Packed, SourceImageOrder::NativeWords},
    {"Mono32f", GraphicsImagePixelFormat::Mono32Float, GraphicsImagePacking::Packed, SourceImageOrder::NativeWords},
    {"Mono10p", GraphicsImagePixelFormat::Mono10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"Mono12p", GraphicsImagePixelFormat::Mono12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"Mono14p", GraphicsImagePixelFormat::Mono14, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerGR8", GraphicsImagePixelFormat::BayerGR8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BayerGR10", GraphicsImagePixelFormat::BayerGR10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerGR12", GraphicsImagePixelFormat::BayerGR12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerGR14", GraphicsImagePixelFormat::BayerGR14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerGR16", GraphicsImagePixelFormat::BayerGR16, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    {"BayerGR10p", GraphicsImagePixelFormat::BayerGR10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerGR12p", GraphicsImagePixelFormat::BayerGR12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerGR14p", GraphicsImagePixelFormat::BayerGR14, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerRG8", GraphicsImagePixelFormat::BayerRG8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BayerRG10", GraphicsImagePixelFormat::BayerRG10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerRG12", GraphicsImagePixelFormat::BayerRG12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerRG14", GraphicsImagePixelFormat::BayerRG14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerRG16", GraphicsImagePixelFormat::BayerRG16, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    {"BayerRG10p", GraphicsImagePixelFormat::BayerRG10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerRG12p", GraphicsImagePixelFormat::BayerRG12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerRG14p", GraphicsImagePixelFormat::BayerRG14, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerGB8", GraphicsImagePixelFormat::BayerGB8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BayerGB10", GraphicsImagePixelFormat::BayerGB10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerGB12", GraphicsImagePixelFormat::BayerGB12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerGB14", GraphicsImagePixelFormat::BayerGB14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerGB16", GraphicsImagePixelFormat::BayerGB16, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    {"BayerGB10p", GraphicsImagePixelFormat::BayerGB10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerGB12p", GraphicsImagePixelFormat::BayerGB12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerGB14p", GraphicsImagePixelFormat::BayerGB14, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerBG8", GraphicsImagePixelFormat::BayerBG8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BayerBG10", GraphicsImagePixelFormat::BayerBG10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerBG12", GraphicsImagePixelFormat::BayerBG12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerBG14", GraphicsImagePixelFormat::BayerBG14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BayerBG16", GraphicsImagePixelFormat::BayerBG16, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    {"BayerBG10p", GraphicsImagePixelFormat::BayerBG10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerBG12p", GraphicsImagePixelFormat::BayerBG12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BayerBG14p", GraphicsImagePixelFormat::BayerBG14, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"RGB8", GraphicsImagePixelFormat::RGB24, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    // PFNC 2.5 §6.5: a fourth alignment byte, not an alpha component.
    {"RGB8a32", GraphicsImagePixelFormat::RGBX32, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BGR8a32", GraphicsImagePixelFormat::BGRX32, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"RGB16", GraphicsImagePixelFormat::RGB48, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    {"BGR8", GraphicsImagePixelFormat::BGR24, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BGR16", GraphicsImagePixelFormat::BGR48, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    // PFNC 2.5 §§3.1.3 and 8.2.1: generic full-scale 4:2:2, not
    // the limited-range YCbCr601/709 formats with the same group shape.
    {"YCbCr422_8", GraphicsImagePixelFormat::YCbCr422_8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"YCbCr422_8_CbYCrY", GraphicsImagePixelFormat::YCbCr422_8_CbYCrY, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"RGBa8", GraphicsImagePixelFormat::RGBA32, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BGRa8", GraphicsImagePixelFormat::BGRA32, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"RGB10", GraphicsImagePixelFormat::RGB10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BGR10", GraphicsImagePixelFormat::BGR10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"RGB12", GraphicsImagePixelFormat::RGB12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BGR12", GraphicsImagePixelFormat::BGR12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"RGB14", GraphicsImagePixelFormat::RGB14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BGR14", GraphicsImagePixelFormat::BGR14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"RGBa10", GraphicsImagePixelFormat::RGBA10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BGRa10", GraphicsImagePixelFormat::BGRA10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"RGBa12", GraphicsImagePixelFormat::RGBA12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BGRa12", GraphicsImagePixelFormat::BGRA12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"RGBa14", GraphicsImagePixelFormat::RGBA14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BGRa14", GraphicsImagePixelFormat::BGRA14, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"RGBa16", GraphicsImagePixelFormat::RGBA64, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    {"BGRa16", GraphicsImagePixelFormat::BGRA64, GraphicsImagePacking::Packed, SourceImageOrder::LittleEndianWords},
    // PFNC 2.5 §§6.3.1, 6.6, 6.7: no per-pixel gap in these p layouts.
    // The common qualifier requires an actual declared byte-strided line.
    {"RGB10p", GraphicsImagePixelFormat::RGB10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BGR10p", GraphicsImagePixelFormat::BGR10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"RGB12p", GraphicsImagePixelFormat::RGB12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BGR12p", GraphicsImagePixelFormat::BGR12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"RGBa10p", GraphicsImagePixelFormat::RGBA10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BGRa10p", GraphicsImagePixelFormat::BGRA10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"RGBa12p", GraphicsImagePixelFormat::RGBA12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BGRa12p", GraphicsImagePixelFormat::BGRA12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BiColorRGBG8", GraphicsImagePixelFormat::BiColorRGBG8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BiColorRGBG10", GraphicsImagePixelFormat::BiColorRGBG10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BiColorRGBG10p", GraphicsImagePixelFormat::BiColorRGBG10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BiColorRGBG12", GraphicsImagePixelFormat::BiColorRGBG12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BiColorRGBG12p", GraphicsImagePixelFormat::BiColorRGBG12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BiColorBGRG8", GraphicsImagePixelFormat::BiColorBGRG8, GraphicsImagePacking::Packed, SourceImageOrder::Bytes},
    {"BiColorBGRG10", GraphicsImagePixelFormat::BiColorBGRG10, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BiColorBGRG10p", GraphicsImagePixelFormat::BiColorBGRG10, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    {"BiColorBGRG12", GraphicsImagePixelFormat::BiColorBGRG12, GraphicsImagePacking::LowBits, SourceImageOrder::LittleEndianWords},
    {"BiColorBGRG12p", GraphicsImagePixelFormat::BiColorBGRG12, GraphicsImagePacking::Packed, SourceImageOrder::LsbPacked},
    // GigE Vision grouped pairs use a different standard identity and byte
    // arrangement than PFNC's contiguous packed code sequence.
    {"Mono10Packed", GraphicsImagePixelFormat::Mono10, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"Mono12Packed", GraphicsImagePixelFormat::Mono12, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerGR10Packed", GraphicsImagePixelFormat::BayerGR10, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerRG10Packed", GraphicsImagePixelFormat::BayerRG10, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerGB10Packed", GraphicsImagePixelFormat::BayerGB10, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerBG10Packed", GraphicsImagePixelFormat::BayerBG10, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerGR12Packed", GraphicsImagePixelFormat::BayerGR12, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerRG12Packed", GraphicsImagePixelFormat::BayerRG12, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerGB12Packed", GraphicsImagePixelFormat::BayerGB12, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
    {"BayerBG12Packed", GraphicsImagePixelFormat::BayerBG12, GraphicsImagePacking::PackedPairs, SourceImageOrder::GevPackedPairs},
};

/** Resolves only the reported standard domain, without inferring from a numeric value. */
[[nodiscard]] inline std::string_view sourcePixelAuthority(const GraphicsFormatIdentity& identity) noexcept
{
    if (!identity.vendorAuthority.empty()) return {};
    if (isCanonicalStandardLayoutFormat(identity)) return identity.authority;
    if (identity.authority == GraphicsFormatAuthority::GenTL)
    {
        // Keep the standard namespaces distinct.
        if (identity.namespaceCode == 4U) return GraphicsFormatAuthority::Pfnc;
        if (identity.namespaceCode == 1U) return GraphicsFormatAuthority::GigEVision;
    }
    return {};
}

[[nodiscard]] inline const GraphicsRegisteredFormat* sourceRegisteredPixelFormat(const GraphicsFormatIdentity& identity) noexcept
{
    const auto authority = sourcePixelAuthority(identity);
    return authority.empty() ? nullptr : GraphicsFormatRegistry::find(authority, identity.code);
}

struct SourceLayoutResolution
{
    const GraphicsRegisteredFormat* format = nullptr;
    bool conflict = false;
};

/** A documented equivalent byte layout is separate from the reported source fact. */
[[nodiscard]] inline SourceLayoutResolution resolveSourceLayout(
    const std::optional<GraphicsFormatIdentity>& reported,
    const std::optional<GraphicsFormatIdentity>& standardLayout) noexcept
{
    const auto* actual = reported ? sourceRegisteredPixelFormat(*reported) : nullptr;
    if (!standardLayout) return {actual, false};
    if (!isCanonicalStandardLayoutFormat(*standardLayout)) return {nullptr, true};
    const auto* standard = sourceRegisteredPixelFormat(*standardLayout);
    if (!standard) return {nullptr, true};
    // A reported standard code (even an unknown one) is not a vendor code
    // that can be given another standard layout by an adapter.
    if (reported && !sourcePixelAuthority(*reported).empty() && actual != standard)
        return {nullptr, true};
    return {standard, false};
}

[[nodiscard]] inline const GraphicsRegisteredFormat* sourceRasterFormat(
    const GraphicsSampleComponentLayout& layout, const GraphicsSamplePartLayout& part) noexcept
{
    const auto component = resolveSourceLayout(layout.format, layout.standardLayoutFormat);
    const auto plane = resolveSourceLayout(part.format, part.standardLayoutFormat);
    if (component.conflict || plane.conflict
        || (component.format && plane.format && component.format != plane.format))
        return nullptr;
    // An explicit noninterpretable part cannot be silently relabelled using
    // a different logical component. A matching repeated vendor report may
    // use the component's documented exact single-part layout.
    if (part.format && !plane.format && component.format
        && (!layout.standardLayoutFormat || !layout.format || *part.format != *layout.format))
        return nullptr;
    return component.format ? component.format : plane.format;
}

/** The registered format of all samples of a component that has at least one part, or null. */
[[nodiscard]] inline const GraphicsRegisteredFormat* registeredSourceFormat(
    const GraphicsSampleComponentLayout& layout) noexcept
{
    return layout.parts.size() == 1U ? sourceRasterFormat(layout, layout.parts.front())
                                     : resolveSourceLayout(layout.format, layout.standardLayoutFormat).format;
}

/**
 * Official GenTL 1.6 §6.4.4.5 PAYLOAD_TYPE_JPEG (5) and PART_DATATYPE_JPEG (10).
 * Neither is a PFNC pixel-format identifier. The declared encoding, never
 * the first bytes or a reported name, identifies the compressed part.
 */
[[nodiscard]] inline bool isGenTlJpeg(const GraphicsFormatIdentity& identity) noexcept
{
    return !identity.namespaceCode && identity.vendorAuthority.empty()
        && ((identity.authority == GraphicsFormatAuthority::GenTLPayloadType && identity.code == 5U)
            || (identity.authority == GraphicsFormatAuthority::GenTLPartDataType && identity.code == 10U));
}

[[nodiscard]] inline std::optional<SourceViewShape> encodedJpegView(
    const GraphicsSampleComponentLayout& layout, const GraphicsSamplePartLayout& part) noexcept
{
    if (part.kind != GraphicsSampleStorageKind::Encoded || part.raster || part.firstBitOffset != 0U)
        return std::nullopt;
    const bool jpeg = part.encoding ? isGenTlJpeg(*part.encoding)
                                    : (layout.format && isGenTlJpeg(*layout.format))
                                        || (part.format && isGenTlJpeg(*part.format));
    if (!jpeg) return std::nullopt;
    const auto* componentExtent = layout.extent && layout.extent->height ? &*layout.extent : nullptr;
    const auto* partExtent = part.extent && part.extent->height ? &*part.extent : nullptr;
    if (layout.extent && part.extent
        && (layout.extent->width != part.extent->width
            || (componentExtent && partExtent && componentExtent->height != partExtent->height)))
        return std::nullopt;
    const auto* extent = componentExtent ? componentExtent : partExtent;
    constexpr auto maxInt = static_cast<std::uint64_t>((std::numeric_limits<int>::max)());
    if (!extent || extent->width == 0U || *extent->height == 0U
        || extent->width > maxInt || *extent->height > maxInt) return std::nullopt;
    const auto width = static_cast<int>(extent->width);
    // Jpeg's existing typed interface has no addressable sample rows; its
    // positive stride member is only a placeholder. The original part has
    // no raster stride and its actual compressed byte count is authoritative.
    return SourceViewShape{SourceViewKind::Image, width, static_cast<int>(*extent->height), width,
                           0U, 1U, GraphicsImagePixelFormat::Jpeg, GraphicsImagePacking::Packed};
}

[[nodiscard]] inline std::optional<SourceViewShape> sourceViewShape(
    const GraphicsSampleComponentLayout& layout, const std::size_t partIndex) noexcept
{
    // A typed alias is an exact view of one source part, never a conversion.
    if (layout.parts.size() != 1U || partIndex != 0U) return std::nullopt;
    const auto& part = layout.parts[partIndex];
    if (part.kind == GraphicsSampleStorageKind::Encoded) return encodedJpegView(layout, part);
    const auto* format = sourceRasterFormat(layout, part);
    if (!format || part.kind != GraphicsSampleStorageKind::Raster || part.encoding || part.firstBitOffset != 0U
        || !part.extent || !part.extent->height || !part.raster
        || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded || !part.raster->rowStrideBits
        || *part.raster->rowStrideBits % 8U != 0U) return std::nullopt;
    const auto width = part.extent->width;
    const auto height = *part.extent->height;
    const auto stride = *part.raster->rowStrideBits / 8U;
    if (layout.extent && (layout.extent->width != width || layout.extent->height != height)) return std::nullopt;
    constexpr auto maxInt = static_cast<std::uint64_t>((std::numeric_limits<int>::max)());
    // Physical bytes per row can be fewer than logical columns (Mono1p).
    // The selected image interpretation validates its exact minimum row
    // bytes below; the separate dense Range Z rule still requires Float32.
    if (width == 0U || height == 0U || width > maxInt || height > maxInt || stride > maxInt
        || stride == 0U || height > (std::numeric_limits<std::size_t>::max)() / stride)
        return std::nullopt;
    const auto bytes = static_cast<std::size_t>(stride * height);
    const auto w = static_cast<int>(width), h = static_cast<int>(height), row = static_cast<int>(stride);
    const std::uint16_t one = 1U;
    const auto nativeOrder = *reinterpret_cast<const std::uint8_t*>(&one) == 1U
        ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
    if (format->kind == GraphicsRegisteredFormatKind::Image)
    {
        for (const auto& interpretation : kSourceImageViews)
        {
            if (interpretation.standardName != format->name) continue;
            if (interpretation.order == SourceImageOrder::LittleEndianWords
                && part.byteOrder != GraphicsSampleByteOrder::LittleEndian) return std::nullopt;
            if (interpretation.order == SourceImageOrder::NativeWords
                && (part.byteOrder != nativeOrder
                    || (interpretation.pixelFormat == GraphicsImagePixelFormat::Mono32Float
                        && (sizeof(float) != 4U || !std::numeric_limits<float>::is_iec559)))) return std::nullopt;
            // PFNC p defines the low-bit-first packed code sequence; do not
            // project an explicitly conflicting source order. Unknown source
            // word order is not inferred for the word formats above.
            if (interpretation.order == SourceImageOrder::LsbPacked
                && ((part.byteOrder != GraphicsSampleByteOrder::LittleEndian
                        && part.byteOrder != GraphicsSampleByteOrder::Unspecified
                        && part.byteOrder != GraphicsSampleByteOrder::NotApplicable)
                    || (part.bitOrder != GraphicsSampleBitOrder::LeastSignificantFirst
                        && part.bitOrder != GraphicsSampleBitOrder::Unspecified))) return std::nullopt;
            // The fixed GigE Vision grouping is not a scalar word or a
            // contiguous bitstream. Only complete two-pixel groups in known
            // byte-strided rows are qualified here.
            if (interpretation.order == SourceImageOrder::GevPackedPairs
                && ((w & 1) != 0
                    || (part.byteOrder != GraphicsSampleByteOrder::Unspecified
                        && part.byteOrder != GraphicsSampleByteOrder::NotApplicable)
                    || (part.bitOrder != GraphicsSampleBitOrder::Unspecified
                        && part.bitOrder != GraphicsSampleBitOrder::NotApplicable))) return std::nullopt;
            if (GraphicsImageValidation::layoutFailure(interpretation.pixelFormat, interpretation.packing,
                w, h, row, bytes) != GraphicsImageFailure::None) return std::nullopt;
            return SourceViewShape{SourceViewKind::Image, w, h, row, bytes,
                graphics_image_detail::componentAlignment(interpretation.pixelFormat, interpretation.packing),
                interpretation.pixelFormat, interpretation.packing};
        }
        return std::nullopt;
    }

    // C32f is a single coordinate plane. Range retains the source float codes
    // and interprets its own calibrated values and validity mask separately.
    if (format->name == "Coord3D_C32f" && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559
        && stride == width * sizeof(float) && part.byteOrder == nativeOrder && width * height <= maxInt)
        return SourceViewShape{SourceViewKind::RangeZFloat32, w, h, row, bytes, alignof(float)};
    return std::nullopt;
}

/** Natural alignment required only when the source has an actual exact typed alias. */
[[nodiscard]] inline std::size_t sourceViewAlignment(
    const GraphicsSampleComponentLayout& layout, const std::size_t partIndex) noexcept
{
    const auto shape = sourceViewShape(layout, partIndex);
    return shape ? shape->alignment : alignof(std::uint8_t);
}
} // namespace graphics_frame_detail

/**
 * Whether the declared original part has an exact existing image interpretation.
 * This does not test storage ownership or promise zero-copy placement. An unknown
 * or incompatible source can still be retained without inventing a typed view.
 */
[[nodiscard]] inline bool graphicsSourceCanAliasImage(const GraphicsSampleComponentLayout& layout,
                                                       const std::size_t partIndex, const std::size_t readableBytes) noexcept
{
    const auto shape = graphics_frame_detail::sourceViewShape(layout, partIndex);
    return shape && shape->kind == graphics_frame_detail::SourceViewKind::Image && shape->matchesReadableBytes(readableBytes);
}

/** Whether the original part can be viewed as dense native-endian Float32 Range Z without conversion. */
[[nodiscard]] inline bool graphicsSourceCanAliasRangeZ(const GraphicsSampleComponentLayout& layout,
                                                        const std::size_t partIndex, const std::size_t readableBytes) noexcept
{
    const auto shape = graphics_frame_detail::sourceViewShape(layout, partIndex);
    return shape && shape->kind == graphics_frame_detail::SourceViewKind::RangeZFloat32 && shape->matchesReadableBytes(readableBytes);
}
