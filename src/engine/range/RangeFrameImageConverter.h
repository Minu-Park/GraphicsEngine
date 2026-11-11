#pragma once

/**
 * @file RangeFrameImageConverter.h
 * @brief Converts organized RangeFrame channels into RGB QImage frames for 2D display.
 *
 * Keeps two alternating output-sized RGB buffers for the Range2D path. Scalar values are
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
#include <QRect>

#include <cstddef>
#include <atomic>
#include <limits>
#include <vector>

class RangeFrameImageConverter final
{
public:
    /**
     * Converts only the requested source extent at no more than source resolution.
     * A null rectangle requests the whole source. Auto/FirstFrame ranges always
     * inspect the complete source, independently of the visible rectangle.
     * A nonzero revision caches that range for an immutable source revision;
     * callers must change it when samples or validity change. Zero disables reuse.
     */
    [[nodiscard]] QImage convert(const RangeFrame& frame, RangeFrameChannel channel,
                                 const RangeImageDisplayOptions& displayOpts = {},
                                 const QRect& sourceRect = {}, const QSize& outputSize = {},
                                 std::uint64_t sourceRevision = 0,
                                 const std::atomic<bool>* cancelled = nullptr);
    /** Whole-source range resolved by the last conversion, suitable for exact export. */
    [[nodiscard]] RangeImageDisplayOptions resolvedOptions() const { return m_resolvedOptions; }
    void resetPinnedRange();

    /** Number of entries in the Rainbow lookup table used for scalar coloring. */
    static constexpr int kRainbowLutSize = 4096;

private:
    ImageBufferPair m_buffers;
    float m_pinnedMin = 0.0F;
    float m_pinnedMax = 1.0F;
    bool m_hasPinnedRange = false;
    RainbowRangeKey m_pinnedRangeKey = RainbowRangeKey::Height;
    RangeImageDisplayOptions m_resolvedOptions;
    std::uint64_t m_cachedRevision = 0;
    RangeFrameChannel m_cachedChannel = RangeFrameChannel::Range;
    RangeImageDisplayOptions m_cachedOptions;
    double m_cachedMin = 0.0;
    double m_cachedMax = 1.0;
    // Per-worker partials for the automatic range scan, reused across frames.
    std::vector<float> m_rowMin;
    std::vector<float> m_rowMax;
    std::vector<std::uint8_t> m_rowFound;
};
