#pragma once
#include "engine/GraphicsImage.h"
#include <QImage>
#include <QRect>
#include <QString>

/** @brief Holds a bounded visual preview and its exact source-pixel crop. */
struct GraphicsImagePreview {
    QImage image;
    QRect sourceRect;
    QString error;
};

/** @brief Previews common unpacked images through the owning native conversion path.
 * @note Bounds use source pixels, maximumDimension is 1..2048, and crop conversion
 *       is limited to 64 MiB at four bytes per pixel. No automatic contrast or source mutation.
 */
[[nodiscard]] GraphicsImagePreview makeGraphicsImagePreview(const GraphicsImage& image,
    const QRect& sourceRect, int maximumDimension = 1024);
