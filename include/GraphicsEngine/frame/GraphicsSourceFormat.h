#pragma once

/**
 * @file GraphicsSourceFormat.h
 * @brief Internal: which registered format a source component has.
 */

#include "GraphicsFormatRegistry.h"
#include "GraphicsSampleComponent.h"

#include <optional>
#include <string_view>

namespace graphics_frame_detail
{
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
    // GigE Vision has formats in common with PFNC, under the same codes. The registry lists only its own ones.
    const bool shared = reported && !actual && reported->code == standardLayout->code
        && sourcePixelAuthority(*reported) == GraphicsFormatAuthority::GigEVision
        && sourcePixelAuthority(*standardLayout) == GraphicsFormatAuthority::Pfnc;
    // Any other reported standard code (even an unknown one) is not a vendor code
    // that can be given another standard layout by an adapter.
    if (reported && !sourcePixelAuthority(*reported).empty() && actual != standard && !shared)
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

/** Whether the bytes of a component are one JPEG image. */
[[nodiscard]] inline bool isJpeg(const GraphicsSampleComponentLayout& layout) noexcept
{
    if (layout.parts.size() != 1U) return false;
    const auto& part = layout.parts.front();
    if (part.kind != GraphicsSampleStorageKind::Encoded) return false;
    if (part.encoding) return isGenTlJpeg(*part.encoding);
    return (layout.format && isGenTlJpeg(*layout.format)) || (part.format && isGenTlJpeg(*part.format));
}
} // namespace graphics_frame_detail
