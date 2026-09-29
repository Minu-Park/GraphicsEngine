#pragma once

/**
 * @file RangeFrameImageConverter.h
 * @brief Converts organized RangeFrame channels into RGB QImage frames for 2D display.
 *
 * Keeps two alternating RGB QImage buffers for the Range2D path. Scalar values are
 * linearly normalized and colored through a Rainbow lookup table (within one
 * 8-bit level of `sampleRainbow()` per channel) using the scalar range mode
 * from RangeImageDisplayOptions (FrameAuto / FirstFrame / Fixed). Range2D's
 * Range channel and the 3D Height source share the canonical RangeFrame Z
 * domain; original RGB remains available as a direct source, and the original
 * RangeFrame remains authoritative for hover and analysis.
 */

#include "engine/GraphicsSceneTypes.h"
#include "engine/backends/ImageBufferPair.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QImage>

#include <cstddef>
#include <limits>
#include <vector>

class RangeFrameImageConverter final
{
public:
    [[nodiscard]] QImage convert(const RangeFrame& frame, RangeFrameChannel channel,
                                 const RangeImageDisplayOptions& displayOpts = {});
    void resetPinnedRange();

    /** Number of entries in the Rainbow lookup table used for scalar coloring. */
    static constexpr int kRainbowLutSize = 4096;

private:
    void rebuildHeightValues(const RangeFrame& frame, std::size_t count);

private:
    ImageBufferPair m_buffers;
    float m_pinnedMin = 0.0F;
    float m_pinnedMax = 1.0F;
    bool m_hasPinnedRange = false;
    RainbowRangeKey m_pinnedRangeKey = RainbowRangeKey::Height;
    std::vector<float> m_heightValues;
    // Per-row partials for the automatic range scan, reused across frames.
    std::vector<float> m_rowMin;
    std::vector<float> m_rowMax;
    std::vector<std::uint8_t> m_rowFound;
};
