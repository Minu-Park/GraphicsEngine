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
/** A declared standard byte equivalence uses a canonical standard key, not a transport or vendor alias. */
[[nodiscard]] inline bool isCanonicalStandardLayoutFormat(const GraphicsFormatIdentity& identity) noexcept
{
    return !identity.namespaceCode && identity.vendorAuthority.empty()
        && (identity.authority == GraphicsFormatAuthority::Pfnc || identity.authority == GraphicsFormatAuthority::GigEVision);
}

/** Whether the channels that a producer declares are complete enough to be stored and read. */
[[nodiscard]] inline const char* declaredChannelProblem(const GraphicsSampleComponentLayout& layout) noexcept
{
    if (layout.channels.size() > kMaximumChannels) return "there are too many channels";
    if (layout.mosaic)
    {
        const auto& mosaic = *layout.mosaic;
        if (layout.channels.empty()) return "a mosaic pattern needs a declared channel";
        if (mosaic.columns == 0U || mosaic.rows == 0U || mosaic.colors.size() > kMaximumMosaicColors
            || std::uint64_t{mosaic.columns} * mosaic.rows != mosaic.colors.size())
            return "the mosaic pattern does not have columns * rows colors";
    }
    for (const auto& channel : layout.channels)
    {
        // A channel without a position is known but unreadable. That does not prevent retaining it.
        if (!channel.position) continue;
        const auto& position = *channel.position;
        if (position.part >= layout.parts.size()) return "a channel refers to a part that does not exist";
        const auto& part = layout.parts[position.part];
        if (part.kind == GraphicsSampleStorageKind::Encoded || part.encoding)
            return "compressed samples have no position";
        if (position.bitRanges.size() > kMaximumBitRanges) return "a channel has too many bit ranges";
        if (const char* const problem = channelProblem(channel, position)) return problem;
    }
    return nullptr;
}

/** The source model describes bytes, not decoder support or interpreted sample values. */
[[nodiscard]] inline const char* sourceLayoutProblem(const GraphicsSampleComponentLayout& layout) noexcept
{
    if (layout.format && layout.format->authority.empty()) return "a reported source format identity is missing";
    if (layout.standardLayoutFormat && !isCanonicalStandardLayoutFormat(*layout.standardLayoutFormat))
        return "the documented standard layout needs a canonical standard identity";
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
        if (part.standardLayoutFormat && !isCanonicalStandardLayoutFormat(*part.standardLayoutFormat))
            return "the documented standard part layout needs a canonical standard identity";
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
    return declaredChannelProblem(layout);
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
