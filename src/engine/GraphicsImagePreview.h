#pragma once
#include "engine/GraphicsImage.h"
#include <QImage>
#include <QRect>
#include <QString>

struct RangeFrame;

/** @brief Holds a bounded visual preview and its exact source-pixel crop. */
struct GraphicsImagePreview {
    QImage image;
    QRect sourceRect;
    QString error;
};

/** @brief Previews common unpacked images through the owning native conversion path.
 * @note Bounds use source pixels. Zero maximumDimension preserves native dimensions;
 *       1..2048 explicitly requests downscaling. Crop conversion
 *       is limited to 64 MiB at four bytes per pixel. No automatic contrast or source mutation.
 */
[[nodiscard]] GraphicsImagePreview makeGraphicsImagePreview(const GraphicsImage& image,
    const QRect& sourceRect, int maximumDimension = 0);

/** @brief Colors native Z with the whole-source automatic Rainbow range.
 * @note Uses the same crop bound as image previews. Explicit downscaling
 * samples the nearest source cell, including its original validity.
 */
[[nodiscard]] GraphicsImagePreview makeGraphicsRangePreview(const RangeFrame& range,
    const QRect& sourceRect, int maximumDimension = 0);
