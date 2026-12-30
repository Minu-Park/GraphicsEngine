#pragma once

/**
 * @file GraphicsSampleLayout.h
 * @brief Identity and physical layout of original machine-vision samples.
 *
 * These values describe source data independently of frame storage or a decoder.
 * They do not create a frame, allocate memory, or assert that a format can be decoded.
 */

#include "GraphicsSampleChannels.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

/** Names of authorities used by standard format identities. The strings are part of identity. */
namespace GraphicsFormatAuthority
{
inline constexpr char Pfnc[] = "PFNC";
inline constexpr char GigEVision[] = "GigEVision";
inline constexpr char GenTL[] = "GenTL";
/** GenTL 1.6 PAYLOADTYPE_INFO_IDS, distinct from its pixel-format namespaces. */
inline constexpr char GenTLPayloadType[] = "GenTL.PayloadType";
/** GenTL 1.6 PARTDATATYPE_IDS, distinct from a pixel format or buffer payload type. */
inline constexpr char GenTLPartDataType[] = "GenTL.PartDataType";
inline constexpr char Native[] = "GraphicsEngine";
inline constexpr char Vendor[] = "Vendor";
}

/**
 * @brief Exact identity of a declared encoding, not its display name or a guessed format.
 *
 * A transport identity can carry a numeric namespace as reported by the transport.
 * Vendor-defined namespaces also need an identified vendor authority. A standard
 * PFNC or GigE Vision registry identity has neither. Values are not narrowed to
 * the 32-bit PFNC identifier size: other namespaces may use wider codes.
 */
struct GraphicsFormatIdentity
{
    std::string authority;
    std::uint64_t code = 0U;
    std::optional<std::uint64_t> namespaceCode;
    std::string vendorAuthority;

    [[nodiscard]] bool operator==(const GraphicsFormatIdentity& other) const noexcept
    {
        return authority == other.authority && code == other.code
            && namespaceCode == other.namespaceCode && vendorAuthority == other.vendorAuthority;
    }

    [[nodiscard]] bool operator!=(const GraphicsFormatIdentity& other) const noexcept { return !(*this == other); }
};

/**
 * @brief A sample grid or linear array, in logical samples, not storage bytes.
 *
 * A missing height means a one-dimensional array; a missing extent in a part
 * means its sample grid is not described. Plane extents describe the plane's own
 * sampling grid, which can differ from the full component (e.g. subsampled chroma).
 */
struct GraphicsSampleExtent
{
    std::uint64_t width = 0U;
    std::optional<std::uint64_t> height;
};

enum class GraphicsSampleStorageKind : std::uint8_t
{
    Raster,
    Array,
    Encoded,
    Opaque
};

/**
 * @brief How a packed raster crosses line boundaries.
 *
 * PFNC permits both line padding and continuous image packing. In image-continuous
 * packing a group may cross a line, so a decoder cannot always derive the first
 * sample of a row by multiplying a row stride.
 */
enum class GraphicsSampleRowBoundary : std::uint8_t
{
    LinePadded,
    ImageContinuous
};

struct GraphicsRasterLayout
{
    GraphicsSampleRowBoundary boundary = GraphicsSampleRowBoundary::LinePadded;
    /** Physical distance between row starts, including padding; only for affine, line-padded rows. */
    std::optional<std::uint64_t> rowStrideBits;
};

/** Original addressing of a source part, when reported; these are not local memory addresses. */
struct GraphicsSamplePartAddress
{
    std::optional<std::uint64_t> partId;
    std::optional<std::uint64_t> partType;
    std::optional<std::uint64_t> dataOffset;
    std::optional<std::uint64_t> flowId;
    std::optional<std::uint64_t> flowOffset;
    /** Source-reported geometry, offsets and padding, when known, not inferred from byte extent. */
    std::optional<std::uint64_t> reportedWidth;
    std::optional<std::uint64_t> reportedHeight;
    std::optional<std::uint64_t> reportedDeliveredHeight;
    std::optional<std::uint64_t> reportedXOffset;
    std::optional<std::uint64_t> reportedYOffset;
    std::optional<std::uint64_t> reportedXPadding;
    std::optional<std::uint64_t> reportedYPadding;
};

/**
 * @brief Physical layout of one ordered source part.
 *
 * The part's own format is optional when only its enclosing component format
 * defines the plane. Encoded parts retain their codec identity separately from
 * the logical sample format. The actual readable extent belongs to the byte
 * span associated with this layout, not to a second length in the descriptor.
 */
struct GraphicsSamplePartLayout
{
    /** Format identity actually reported for this part, when available. */
    std::optional<GraphicsFormatIdentity> format;
    /** Reported label, when present; it is metadata, not part of the format key. */
    std::string reportedFormatName;
    GraphicsSampleStorageKind kind = GraphicsSampleStorageKind::Opaque;
    std::optional<GraphicsSampleExtent> extent;
    std::optional<GraphicsRasterLayout> raster;
    /** First sample/group bit within the first source byte, for uncompressed samples (also arrays). */
    std::uint8_t firstBitOffset = 0U;
    GraphicsSampleByteOrder byteOrder = GraphicsSampleByteOrder::Unspecified;
    GraphicsSampleBitOrder bitOrder = GraphicsSampleBitOrder::Unspecified;
    std::optional<GraphicsFormatIdentity> encoding;
    GraphicsSamplePartAddress source;
    /** Documented exact standard physical layout of these bytes, distinct from the reported identity.
     * Use only a canonical PFNC or GigE Vision identity, and omit when the report already specifies it.
     */
    std::optional<GraphicsFormatIdentity> standardLayoutFormat;

    /**
     * Bit position of a line-padded row relative to the source span. Returns no
     * position for image-continuous packing, unknown/non-raster geometry or an
     * unrepresentable row offset. This alone does not validate sample contents or
     * the part's extent against its format or readable storage.
     */
    [[nodiscard]] std::optional<std::uint64_t> rowStartBit(const std::uint64_t row) const noexcept
    {
        if (kind != GraphicsSampleStorageKind::Raster || !extent || !extent->height
            || row >= *extent->height || !raster || raster->boundary != GraphicsSampleRowBoundary::LinePadded
            || !raster->rowStrideBits || *raster->rowStrideBits == 0U || firstBitOffset > 7U)
            return std::nullopt;
        const std::uint64_t first = firstBitOffset;
        const std::uint64_t stride = *raster->rowStrideBits;
        if (row > ((std::numeric_limits<std::uint64_t>::max)() - first) / stride)
            return std::nullopt;
        return first + row * stride;
    }
};

/** Original component identifiers, independent of resource names, registration and capture metadata. */
struct GraphicsSampleComponentAddress
{
    std::optional<std::uint64_t> containerId;
    std::optional<std::uint64_t> groupId;
    std::optional<std::uint64_t> sourceId;
    std::optional<std::uint64_t> regionId;
    std::optional<std::uint64_t> componentId;
    std::optional<std::uint64_t> componentType;
    std::optional<std::uint64_t> purposeId;
};

/**
 * @brief Original encoding and ordered parts of a logical component.
 *
 * This describes a component without requiring a particular transport or memory
 * arrangement. Source part order is meaningful. Capture, calibration and frame
 * identity remain in their existing owning resource contracts.
 */
struct GraphicsSampleComponentLayout
{
    /** Original format identity actually reported for the logical component, if available.
     * No report is different from a reported numeric zero.
     */
    std::optional<GraphicsFormatIdentity> format;
    /** Reported label, when present; it is metadata, not part of the format key. */
    std::string reportedFormatName;
    std::optional<GraphicsSampleExtent> extent;
    GraphicsSampleComponentAddress source;
    std::vector<GraphicsSamplePartLayout> parts;
    /** Documented exact standard physical layout of this component, without relabelling the report.
     * A canonical PFNC or GigE Vision identity, not a second reported fact or converted payload.
     */
    std::optional<GraphicsFormatIdentity> standardLayoutFormat;
    /** How to read a format that GraphicsEngine does not know. Leave this empty for a standard format, whose channels
     * GraphicsEngine derives itself. Channels that are given here always count, also when a later version knows the
     * format. The size of the component is `extent`.
     */
    std::vector<GraphicsChannel> channels;
    /** The filter of a declared channel with the role Mosaic. */
    std::optional<GraphicsMosaicPattern> mosaic;
};
