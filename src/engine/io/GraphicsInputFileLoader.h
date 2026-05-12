#pragma once

/**
 * @file GraphicsInputFileLoader.h
 * @brief Groups file input detection and sensor adapter calls for GraphicsEngine.
 *
 * Owns the lightweight file routing needed by engine core for image, Gocator
 * CSV, and geometry input.
 */

#include "graphics/data/GraphicsData.h"

#include <QImage>
#include <QString>

#include <optional>

class GraphicsInputFileLoader
{
public:
    [[nodiscard]] static bool isImageFile(const QString& filePath);
    [[nodiscard]] static QImage loadImage(const QString& filePath);
    [[nodiscard]] static bool isGocatorCsvFile(const QString& filePath);
    [[nodiscard]] static std::optional<RangeFrame> loadGocatorCsv(const QString& filePath);
};
