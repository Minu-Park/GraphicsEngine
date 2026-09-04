#pragma once

/**
 * @file GraphicsInputFileLoader.h
 * @brief Groups file input detection and sensor adapter calls for GraphicsEngine.
 *
 * Owns the lightweight image decoder used by engine core and offline sources.
 */

#include <QImage>
#include <QString>

class GraphicsInputFileLoader
{
public:
    [[nodiscard]] static bool isImageFile(const QString& filePath);
    [[nodiscard]] static QImage loadImage(const QString& filePath);
};
