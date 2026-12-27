#pragma once

/**
 * @file GraphicsSceneFileIO.h
 * @brief Reads and writes GraphicsFrame files and VTK XML interchange files.
 */

#include "engine/io/GraphicsSceneFileLoader.h"

#include "engine/io/GraphicsFileSaveResult.h"

#include <QString>
#include <cstddef>
#include <memory>
#include <functional>
#include <vector>

class QIODevice;

namespace GraphicsSceneFileIO
{
/**
 * Byte alignment of every encoded image or original source part payload, measured from the encoded
 * stream start. It is part of the file format and identical on every platform;
 * a reader rejects an image blob whose padding is not smaller than this value.
 * Sample arrays use `alignof(T)`, which must not exceed it.
 */
inline constexpr std::size_t kPayloadAlignment = 8;

/**
 * Resolves one encoded image or sample-array span to separately owned storage;
 * null leaves the encoded span in use. The returned pointer is the span's first
 * byte and must stay valid through the supplied owner; it covers the declared
 * byte count. A sample array additionally requires natural alignment for its
 * element type, and a misaligned result fails the read.
 */
using StorageResolver = std::function<std::shared_ptr<const std::uint8_t>(const std::uint8_t*, std::size_t)>;

/**
 * Writes one native GraphicsFrame at the current position of an open binary device.
 * The caller owns storage, transfer limits, flushing and publication; this function
 * neither closes nor commits the device. Uses the same encoding as .gfd files.
 * Every image and original source part payload starts at a multiple of `kPayloadAlignment` from
 * the stream start (device position zero), and sample arrays are padded to
 * `alignof(T)` from that same base. A stream therefore exposes aligned typed
 * spans whenever its start sits at an aligned address, as a zero-copy frame
 * slot arranges around the stored pixels.
 */
[[nodiscard]] GraphicsFileSaveResult writeGraphicsFrame(const GraphicsFrame& frame, QIODevice& device);

/**
 * Reads one native GraphicsFrame from an open binary, non-sequential device.
 * Counts are checked against remaining bytes before allocating. The caller bounds
 * the complete encoded message and owns device lifetime and transport admission.
 * With storageOwner, the device must be a QBuffer whose backing span is held by
 * that owner: aligned image storage aliases encoded pixels without copying, and
 * aligned range, point-cloud and surface sample arrays alias their encoded spans
 * without allocating. A sample array whose encoded address is not aligned to
 * alignof(T) fails the read; the writer guarantees alignment. A file is
 * readable when its stored GraphicsEngine version is not newer than the running
 * version; a newer one is refused before allocation. The first version is 1.0.0,
 * so there is no older one. The caller must not recycle or modify published bytes
 * while views are retained. Original sample aliases are reconstructed from the
 * corresponding source part, not a second encoded array.
 * storageResolver may replace an encoded image span or sample-array span with
 * independently owned storage covering the declared byte count; it also
 * requires QBuffer. A resolved sample array must be aligned to alignof(T) or
 * the read fails. Without an owner every payload is independently allocated.
 */
[[nodiscard]] GraphicsFrameFileLoadResult readGraphicsFrame(
    QIODevice& device,
    GraphicsFrameContext& context,
    std::shared_ptr<const void> storageOwner = {},
    StorageResolver storageResolver = {});

/** Writes the GraphicsFrame components to a .gfd file as a one-source scene. Display mode is not stored. */
[[nodiscard]] GraphicsFileSaveResult saveGraphicsFrame(const GraphicsFrame& frame, const QString& filePath);

/**
 * Writes a whole scene (every source, in order, with its descriptor and its own
 * GraphicsFrame record) at the current position of an open binary, random-access
 * device. Source IDs must be unique. Payload alignment is relative to the device
 * start. The caller owns flushing and publication.
 */
[[nodiscard]] GraphicsFileSaveResult writeGraphicsScene(
    const std::vector<GraphicsSceneFileSource>& sources, QIODevice& device);

/** Writes a whole scene to a .gfd file through an atomic save file. */
[[nodiscard]] GraphicsFileSaveResult saveGraphicsScene(
    const std::vector<GraphicsSceneFileSource>& sources, const QString& filePath);

/**
 * Reads a whole GFD scene from an open binary, non-sequential device. Every
 * record length is checked against the remaining bytes before decoding, and
 * nothing is published when any source is corrupt, refused or unsupported. The
 * storage owner and resolver have the meaning documented for `readGraphicsFrame`.
 */
[[nodiscard]] GraphicsSceneFileLoadResult readGraphicsScene(
    QIODevice& device,
    GraphicsFrameContext& context,
    std::shared_ptr<const void> storageOwner = {},
    StorageResolver storageResolver = {});

/** Loads a whole .gfd scene; the roots are marked as loaded from a file and have a fresh identity. */
[[nodiscard]] GraphicsSceneFileLoadResult loadGraphicsScene(
    const QString& filePath,
    GraphicsFrameContext& context);

/**
 * @brief Writes ASCII PLY, using points for range-only 2D/default exports.
 * @details Surface3D requests a mesh and falls back to valid points when
 *          triangulation is unavailable. PointCloud3D always selects points.
 */
[[nodiscard]] GraphicsFileSaveResult savePly(const GraphicsFrame& frame,
                                 const QString& filePath,
                                 std::optional<GraphicsDisplayMode> displayMode = std::nullopt);

/**
 * @brief Writes a point cloud or surface as VTK XML PolyData.
 * @details Prefers an available mesh outside PointCloud3D. If triangulation
 *          is unavailable, including in Surface3D, exports valid points.
 */
[[nodiscard]] GraphicsFileSaveResult saveVtp(const GraphicsFrame& frame,
                                 const QString& filePath,
                                 std::optional<GraphicsDisplayMode> displayMode = std::nullopt);

/** The common VTI grid capability used by the Save offer and writer. */
[[nodiscard]] bool supportsVtiGrid(const RangeFrame& frame) noexcept;

/** Writes a supported uniform or orthogonal affine RangeFrame as VTK XML ImageData. */
[[nodiscard]] GraphicsFileSaveResult saveVti(const GraphicsFrame& frame,
                                 const QString& filePath);

/** Writes an organized RangeFrame with explicit point coordinates. */
[[nodiscard]] GraphicsFileSaveResult saveVts(const GraphicsFrame& frame,
                                 const QString& filePath);

/**
 * Loads a one-source .gfd file into an owned GraphicsFrame in @p context. A file
 * holding several sources returns `GraphicsSceneFileError::UnsupportedScope`.
 */
[[nodiscard]] GraphicsFrameFileLoadResult loadGraphicsFrame(
    const QString& filePath,
    GraphicsFrameContext& context);

/** Loads a VTK XML ImageData RangeFrame in @p context. */
[[nodiscard]] GraphicsFrameFileLoadResult loadVti(
    const QString& filePath,
    GraphicsFrameContext& context);

/** Loads a VTK XML StructuredGrid RangeFrame in @p context. */
[[nodiscard]] GraphicsFrameFileLoadResult loadVts(
    const QString& filePath,
    GraphicsFrameContext& context);
} // namespace GraphicsSceneFileIO
