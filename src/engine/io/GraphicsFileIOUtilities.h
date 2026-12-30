#pragma once

#include "engine/GraphicsFrameInternals.h"

#include <QString>

namespace GraphicsFileIO
{
inline constexpr char kImportedGeometryGroup[] = "file-geometry";
/**
 * @brief Names the frame after the absolute path and the filename stem, and marks it as loaded from a file.
 * @param component The one kind of resource that the file holds, or None.
 * @details `GraphicsSceneFileIO::loadGraphicsFrame` sets the mark itself for a GFD file, while
 *          `readGraphicsFrame` leaves it unset, because an arbitrary device is no file.
 */
void setFileMetadata(GraphicsFrameAssembler& builder, const QString& path,
                     GraphicsFrameComponent component = GraphicsFrameComponent::NoComponent);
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
