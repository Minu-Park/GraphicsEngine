#pragma once

/**
 * @file GraphicsSampleComponent.h
 * @brief Canonical source component backed by immutable frame-owned byte spans.
 */

#include "GraphicsSampleLayout.h"
#include "GraphicsSpan.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

/** Existing source bytes of one ordered part, readable until the builder publishes. */
struct GraphicsSamplePartSource
{
    const void* data = nullptr;
    std::size_t bytes = 0U;
};

/**
 * @brief Original source layout and its exact readable parts.
 *
 * The part at each index owns the byte span at the same index. The span size is
 * the readable extent; no separate descriptor length or inferred pixel count
 * authorizes access beyond it. No decoding or normalization is performed here.
 */
struct GraphicsSampleComponent
{
    /** GenDC component part counts are 16-bit. The record uses this same limit. */
    static constexpr std::size_t kMaximumParts = (std::numeric_limits<std::uint16_t>::max)();

    GraphicsSampleComponentLayout layout;
    std::vector<GraphicsSpan<std::uint8_t>> partBytes;

    [[nodiscard]] bool isValid() const noexcept;
};

/** Which sample array in an interpreted resource uses an original byte part directly. */
enum class GraphicsAliasedSample : std::uint8_t
{
    ImagePixels = 1U,
    RangeZ = 2U
};

/** A logical sample view of a source part in the same frame, not a second physical sample array. */
struct GraphicsSampleAlias
{
    GraphicsAliasedSample sample = GraphicsAliasedSample::ImagePixels;
    std::string sourceComponentId;
    std::uint32_t partIndex = 0U;
};

/**
 * Provenance of interpreted or converted samples, without claiming that they
 * share the original sample storage. No part index means the entire component.
 */
struct GraphicsSourceReference
{
    std::string sourceComponentId;
    std::optional<std::uint32_t> partIndex;
};

namespace graphics_frame_detail
{
/** The source model describes bytes, not decoder support or interpreted sample values. */
[[nodiscard]] inline const char* sourceLayoutProblem(const GraphicsSampleComponentLayout& layout) noexcept
{
    if (layout.format.authority.empty()) return "the source format identity is missing";
    if (layout.parts.empty()) return "the source component has no parts";
    if (layout.parts.size() > GraphicsSampleComponent::kMaximumParts) return "there are too many source parts";
    const auto extentValid = [](const std::optional<GraphicsSampleExtent>& extent) {
        return !extent || (extent->width != 0U && (!extent->height || *extent->height != 0U));
    };
    if (!extentValid(layout.extent)) return "the component extent is not positive";
    for (const auto& part : layout.parts)
    {
        if ((part.format && part.format->authority.empty()) || (part.encoding && part.encoding->authority.empty()))
            return "a reported part format identity is missing";
        if (!extentValid(part.extent)) return "the part extent is not positive";
        if (part.firstBitOffset > 7U) return "the first sample bit is outside its first byte";
        switch (part.kind)
        {
        case GraphicsSampleStorageKind::Raster:
        case GraphicsSampleStorageKind::Array:
        case GraphicsSampleStorageKind::Encoded:
        case GraphicsSampleStorageKind::Opaque:
            break;
        default: return "a source part has an unknown storage kind";
        }
        if (part.raster)
        {
            if (part.kind != GraphicsSampleStorageKind::Raster)
                return "a non-raster part has a row layout";
            switch (part.raster->boundary)
            {
            case GraphicsSampleRowBoundary::LinePadded:
                if (part.raster->rowStrideBits && *part.raster->rowStrideBits == 0U)
                    return "a declared row stride is zero";
                break;
            case GraphicsSampleRowBoundary::ImageContinuous:
                if (part.raster->rowStrideBits)
                    return "an image-continuous part cannot declare line-padded row strides";
                break;
            default: return "a source part has an unknown row boundary";
            }
        }
        // Missing source facts may prevent interpretation. They do not prevent retaining the bytes.
    }
    return nullptr;
}

/** First exact, byte-compatible semantic projections. Other sources remain independently readable raw parts. */
enum class SourceViewKind { Mono8, RangeZFloat32 };
struct SourceViewShape
{
    SourceViewKind kind;
    int width;
    int height;
    int stride;
    std::size_t bytes;
};

[[nodiscard]] inline std::optional<SourceViewShape> sourceViewShape(
    const GraphicsSampleComponentLayout& layout, const std::size_t partIndex) noexcept
{
    // An alias is an exact view, not a color/component conversion or inferred format.
    if (layout.parts.size() != 1U || partIndex != 0U) return std::nullopt;
    const auto pfncCode = [](const GraphicsFormatIdentity& format) -> std::optional<std::uint64_t> {
        if (!format.vendorAuthority.empty()) return std::nullopt;
        if (format.authority == GraphicsFormatAuthority::Pfnc && !format.namespaceCode) return format.code;
        // GenTL PIXELFORMAT_NAMESPACE_PFNC_32BIT carries the standard PFNC identifier unchanged.
        if (format.authority == GraphicsFormatAuthority::GenTL && format.namespaceCode == 4U) return format.code;
        return std::nullopt;
    };
    const auto code = pfncCode(layout.format);
    const auto& part = layout.parts[partIndex];
    if (!code || (part.format && pfncCode(*part.format) != code)
        || part.kind != GraphicsSampleStorageKind::Raster || part.encoding || part.firstBitOffset != 0U
        || !part.extent || !part.extent->height || !part.raster
        || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded || !part.raster->rowStrideBits
        || *part.raster->rowStrideBits % 8U != 0U) return std::nullopt;
    const auto width = part.extent->width;
    const auto height = *part.extent->height;
    const auto stride = *part.raster->rowStrideBits / 8U;
    if (layout.extent && (layout.extent->width != width || layout.extent->height != height)) return std::nullopt;
    constexpr auto maxInt = static_cast<std::uint64_t>((std::numeric_limits<int>::max)());
    if (width == 0U || height == 0U || width > maxInt || height > maxInt || stride > maxInt
        || stride < width || height > (std::numeric_limits<std::size_t>::max)() / stride)
        return std::nullopt;
    const auto shape = [&](const SourceViewKind kind) {
        return SourceViewShape{kind, static_cast<int>(width), static_cast<int>(height), static_cast<int>(stride),
                               static_cast<std::size_t>(stride * height)};
    };
    if (*code == 0x01080001U) return shape(SourceViewKind::Mono8);
    // Coord3D_C32f is a single numeric coordinate plane. A derived Range
    // uses the source float codes, with calibration and masks in the Range.
    // Do not alias packed, padded, non-native-endian or transformed floats.
    const std::uint16_t one = 1U;
    const auto nativeOrder = *reinterpret_cast<const std::uint8_t*>(&one) == 1U
        ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
    if (*code == 0x012000BFU && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559
        && stride == width * sizeof(float) && part.byteOrder == nativeOrder
        && width * height <= maxInt) return shape(SourceViewKind::RangeZFloat32);
    return std::nullopt;
}

/** Preserve the alignment of a potential Float32 view through all physical placements. */
[[nodiscard]] inline std::size_t sourcePartAlignment(
    const GraphicsSampleComponentLayout& layout, const std::size_t partIndex) noexcept
{
    const auto shape = sourceViewShape(layout, partIndex);
    return shape && shape->kind == SourceViewKind::RangeZFloat32 ? alignof(float) : alignof(std::uint8_t);
}

[[nodiscard]] inline const char* payloadProblem(const GraphicsSampleComponent& source) noexcept
{
    if (const char* problem = sourceLayoutProblem(source.layout)) return problem;
    if (source.layout.parts.size() != source.partBytes.size())
        return "the source parts and readable spans do not agree";
    for (std::size_t i = 0U; i < source.layout.parts.size(); ++i)
    {
        const auto& part = source.layout.parts[i];
        const auto& bytes = source.partBytes[i];
        if (bytes.empty()) return "a source part has no readable bytes";
        if (part.raster && part.raster->boundary == GraphicsSampleRowBoundary::LinePadded
            && part.raster->rowStrideBits && part.extent && part.extent->height)
        {
            const auto last = part.rowStartBit(*part.extent->height - 1U);
            if (!last || *last / 8U >= bytes.size()) return "the declared rows reach outside the readable part";
        }
    }
    return nullptr;
}
} // namespace graphics_frame_detail

inline bool GraphicsSampleComponent::isValid() const noexcept
{
    return graphics_frame_detail::payloadProblem(*this) == nullptr;
}
