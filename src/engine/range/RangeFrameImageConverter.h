#pragma once

/**
 * @file RangeFrameImageConverter.h
 * @brief Converts organized RangeFrame channels into Grayscale16 QImage frames for 2D display.
 *
 * Keeps a reusable QImage buffer for the Range2D fast path and handles
 * per-channel min/max normalization plus invalid mask filtering.
 */

#include "engine/GraphicsSceneTypes.h"

#include <QImage>

class RangeFrameImageConverter final
{
public:
    [[nodiscard]] QImage convert(const RangeFrame& frame, RangeFrameChannel channel);

private:
    void ensureBuffer(int width, int height);
    [[nodiscard]] bool computeChannelRange(const RangeFrame& frame,
                                           RangeFrameChannel channel,
                                           float& minValue,
                                           float& maxValue) const;

private:
    QImage m_buffer;
};
