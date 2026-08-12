#pragma once

/**
 * @file RangeFrameImageConverter.h
 * @brief Converts organized RangeFrame channels into RGB QImage frames for 2D display.
 *
 * Keeps a reusable RGB QImage buffer for the Range2D path. Scalar values are
 * linearly normalized through the Rainbow sampler using the scalar range mode
 * from RangeImageDisplayOptions (FrameAuto / FirstFrame / Fixed). Range2D's
 * Range channel and the 3D Height source share the canonical RangeFrame Z
 * domain; original RGB remains available as a direct source, and the original
 * RangeFrame remains authoritative for hover and analysis.
 */

#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QImage>

#include <limits>
#include <vector>

class RangeFrameImageConverter final
{
public:
    [[nodiscard]] QImage convert(const RangeFrame& frame, RangeFrameChannel channel,
                                 const RangeImageDisplayOptions& displayOpts = {});
    void resetPinnedRange();

private:
    void rebuildHeightValues(const RangeFrame& frame, std::size_t count);
    void ensureBuffer(int width, int height, QImage::Format format);
    void clearBuffer();
    static void scanMinMax(const std::vector<float>& values, const std::vector<uint8_t>& validMask,
                           std::size_t count, float& outMin, float& outMax);

private:
    QImage m_buffer;
    float m_pinnedMin = 0.0F;
    float m_pinnedMax = 1.0F;
    bool m_hasPinnedRange = false;
    RainbowRangeKey m_pinnedRangeKey = RainbowRangeKey::Height;
    std::vector<float> m_heightValues;
};
