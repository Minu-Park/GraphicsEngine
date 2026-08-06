#pragma once

/**
 * @file RangeFrameImageConverter.h
 * @brief Converts organized RangeFrame channels into scalar or color QImage frames for 2D display.
 *
 * Keeps a reusable QImage buffer for the Range2D fast path.
 * Range channel is linearly normalized to [0, 65535] using the scalar range mode
 * from RangeImageDisplayOptions (FrameAuto / FirstFrame / Fixed).
 * Auxiliary channels (Intensity, Confidence) pass raw uint16 values.
 */

#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QImage>

#include <limits>

class RangeFrameImageConverter final
{
public:
    [[nodiscard]] QImage convert(const RangeFrame& frame, RangeFrameChannel channel,
                                 const RangeImageDisplayOptions& displayOpts = {});
    void resetPinnedRange();

private:
    void ensureBuffer(int width, int height, QImage::Format format);
    void clearBuffer();
    static void scanMinMax(const std::vector<float>& values, const std::vector<uint8_t>& validMask,
                           std::size_t count, float& outMin, float& outMax);

private:
    QImage m_buffer;
    float m_pinnedMin = 0.0F;
    float m_pinnedMax = 1.0F;
    bool m_hasPinnedRange = false;
};
