#pragma once

#include <QString>
#include "engine/GraphicsFrame.h"

namespace GraphicsFileIO
{
inline constexpr char kImportedGeometryGroup[] = "file-geometry";
/** @brief Derives file provenance from the absolute path and filename stem. */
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
