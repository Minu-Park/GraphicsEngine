#pragma once

#include <QString>
#include <GraphicsEngine/GraphicsFrame.h>

namespace GraphicsFileIO
{
inline constexpr char kImportedGeometryGroup[] = "file-geometry";
/**
 * @brief Derives file provenance from the absolute path and filename stem.
 * @details Also sets `loadedFromFile`. Every reach that builds metadata from a
 *          path marks the frame as file-sourced: the scene loader's
 *          `setFrameMetadata`, `GraphicsInputFileLoader`, and
 *          `loadStructuredRange`. `GraphicsSceneFileIO::loadGraphicsFrame` sets the
 *          flag itself for the GFD container, while `readGraphicsFrame` leaves it
 *          unset so a frame read from an arbitrary device adds no file provenance.
 */
[[nodiscard]] GraphicsFrameMetadata metadataForPath(const QString& path);
/** @brief Adds the requested default extension only when the path has none. */
[[nodiscard]] QString withDefaultExtension(const QString& path, const QString& extension);

/**
 * @brief Atomically publishes a fully written staging file to the destination.
 * @details The caller retains ownership of the staging file. Any open, read,
 *          write or commit failure preserves an existing destination.
 */
[[nodiscard]] bool publishStagedFile(const QString& stagingPath,
                                     const QString& destinationPath,
                                     QString& error);
}
