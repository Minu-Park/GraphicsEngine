#pragma once

/**
 * @file RangeFrameImageConverter.h
 * @brief Converts organized RangeFrame channels into Grayscale16 QImage frames for 2D display.
 *
 * Keeps a reusable QImage buffer for the Range2D fast path. Range display uses
 * the raw low 8 bits expanded to 16-bit grayscale, while auxiliary 16-bit
 * channels copy raw values with invalid mask filtering.
 */

#include "engine/GraphicsSceneTypes.h"

#include <QImage>

class RangeFrameImageConverter final
{
public:
    [[nodiscard]] QImage convert(const RangeFrame& frame, RangeFrameChannel channel);

private:
    void ensureBuffer(int width, int height);
    void clearBuffer();

private:
    QImage m_buffer;
};
