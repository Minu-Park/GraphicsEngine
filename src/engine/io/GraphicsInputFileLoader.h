#pragma once

/**
 * @file GraphicsInputFileLoader.h
 * @brief Groups file input detection and sensor adapter calls for GraphicsViewer.
 *
 * Owns the lightweight image decoder used by engine core and offline sources.
 */

#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsSceneFileLoader.h"

#include <QImage>
#include <QString>

class GraphicsInputFileLoader
{
public:
    /** @brief Reports paths routed to original-image decoders by general file input (including color PNM by content). */
    [[nodiscard]] static bool isImageFile(const QString& filePath);
    /** @brief Loads all image pages atomically into @p context, preserving scalar types and resource identity. */
    [[nodiscard]] static GraphicsFrameFileLoadResult loadFrame(
        const QString& filePath,
        GraphicsFrameContext& context);
    /** @brief Single-page 8/16-bit compatibility view; wide or multiple images are rejected. */
    [[nodiscard]] static QImage loadImage(const QString& filePath);
};
