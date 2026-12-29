#include "RangeFrameImageConverter.h"
#include "data/GraphicsRangeReader.h"

#include <QSize>
#include <omp.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

namespace
{
constexpr std::size_t kRangeOpenMpPixelThreshold = 512U * 1024U;

[[nodiscard]] bool shouldParallelizeRows(const int width, const int height) noexcept
{
    if (width <= 0 || height <= 0)
    {
        return false;
    }

    const std::size_t unsignedWidth = static_cast<std::size_t>(width);
    const std::size_t requiredRows =
        (kRangeOpenMpPixelThreshold + unsignedWidth - 1U) / unsignedWidth;
    return static_cast<std::size_t>(height) >= requiredRows;
}

/** The field that is shown for a selected channel. */
[[nodiscard]] RangeFrameChannel shownChannel(const RangeFrameChannel channel, const ScalarFieldSource source) noexcept
{
    switch (source)
    {
    case ScalarFieldSource::Height:
        return RangeFrameChannel::Range;
    case ScalarFieldSource::Intensity:
        return RangeFrameChannel::Intensity;
    case ScalarFieldSource::Confidence:
        return RangeFrameChannel::Confidence;
    case ScalarFieldSource::Scalar:
        break;
    }
    return channel;
}

[[nodiscard]] RainbowRangeKey rainbowRangeKeyFor(const RangeFrameChannel channel) noexcept
{
    // Range shares the canonical Z domain used by Surface3D and PointCloud3D Height coloring.
    return channel == RangeFrameChannel::Intensity ? RainbowRangeKey::Intensity
        : channel == RangeFrameChannel::Confidence ? RainbowRangeKey::Confidence
                                                   : RainbowRangeKey::Height;
}

[[nodiscard]] bool hasRgb(const RangeFrame& frame, const std::size_t pixelCount) noexcept
{
    return frame.rgb.size() == pixelCount * 3U;
}

/**
 * Min/max over the valid samples of a width x height grid; an invalid one is NaN. Contiguous row partitions are scanned
 * in parallel into per-worker partials and combined serially, which avoids
 * OpenMP min/max reductions (not available in MSVC's OpenMP 2.0).
 */
template <typename Values>
[[nodiscard]] bool hasFiniteRange(const Values& values,
                                  const int width,
                                  const int height,
                                  std::vector<double>& rowMin,
                                  std::vector<double>& rowMax,
                                  std::vector<std::uint8_t>& rowFound,
                                  double& outMin,
                                  double& outMax,
                                  const std::atomic<bool>* cancelled)
{
    outMin = std::numeric_limits<double>::max();
    outMax = std::numeric_limits<double>::lowest();
    if (width <= 0 || height <= 0)
    {
        return false;
    }

    // One contiguous partition per existing runtime worker bounds scratch by
    // thread count rather than source height, including very tall narrow grids.
    const int partitions = shouldParallelizeRows(width, height)
        ? std::min(height, omp_get_max_threads()) : 1;
    rowMin.resize(static_cast<std::size_t>(partitions));
    rowMax.resize(static_cast<std::size_t>(partitions));
    rowFound.resize(static_cast<std::size_t>(partitions));
#pragma omp parallel for schedule(static) if(partitions > 1)
    for (int partition = 0; partition < partitions; ++partition)
    {
        double minimum = std::numeric_limits<double>::max();
        double maximum = std::numeric_limits<double>::lowest();
        bool found = false;
        const int firstRow = static_cast<int>(static_cast<std::int64_t>(height) * partition / partitions);
        const int lastRow = static_cast<int>(static_cast<std::int64_t>(height) * (partition + 1) / partitions);
        for (int y = firstRow; y < lastRow; ++y)
        {
            if (cancelled && cancelled->load(std::memory_order_relaxed)) break;
            for (int x = 0; x < width; ++x)
            {
                if ((x & 4095) == 0 && cancelled && cancelled->load(std::memory_order_relaxed)) break;
                const double value = values(x, y);
                if (value != value) continue;
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
                found = true;
            }
        }
        rowMin[static_cast<std::size_t>(partition)] = minimum;
        rowMax[static_cast<std::size_t>(partition)] = maximum;
        rowFound[static_cast<std::size_t>(partition)] = found ? 1U : 0U;
    }

    bool foundValue = false;
    for (std::size_t y = 0; y < rowFound.size(); ++y)
    {
        if (rowFound[y] == 0U)
        {
            continue;
        }
        outMin = std::min(outMin, rowMin[y]);
        outMax = std::max(outMax, rowMax[y]);
        foundValue = true;
    }
    return foundValue;
}

using RgbBytes = std::array<uchar, 3>;

[[nodiscard]] uchar unitToByte(const double value) noexcept
{
    return static_cast<uchar>(std::clamp(value, 0.0, 1.0) * 255.0 + 0.5);
}

[[nodiscard]] RgbBytes colorToBytes(const std::array<double, 3>& color) noexcept
{
    return {unitToByte(color[0]), unitToByte(color[1]), unitToByte(color[2])};
}

/**
 * Rainbow table sampled at kRainbowLutSize evenly spaced normalized values.
 * The steepest channel changes by 4 * 255 levels over [0, 1], so nearest-entry
 * lookup differs from sampleRainbow() by at most one 8-bit level per channel.
 */
[[nodiscard]] const std::vector<RgbBytes>& rainbowLut()
{
    static const std::vector<RgbBytes> table = []()
    {
        constexpr int size = RangeFrameImageConverter::kRainbowLutSize;
        std::vector<RgbBytes> entries(static_cast<std::size_t>(size));
        for (int index = 0; index < size; ++index)
        {
            entries[static_cast<std::size_t>(index)] =
                colorToBytes(sampleRainbow(static_cast<double>(index) / static_cast<double>(size - 1)));
        }
        return entries;
    }();
    return table;
}

[[nodiscard]] double safeRangeMax(const double minValue, const double maxValue) noexcept
{
    return maxValue > minValue ? maxValue : minValue + 1.0;
}

}

QImage RangeFrameImageConverter::convert(const GraphicsRangeHandle& frameHandle,
                                         const RangeFrameChannel channel,
                                         const RangeImageDisplayOptions& displayOpts,
                                         const QRect& requestedRect, const QSize& requestedSize,
                                         const std::uint64_t sourceRevision,
                                         const std::atomic<bool>* cancelled)
{
    if (cancelled && cancelled->load(std::memory_order_relaxed)) return {};
    const GraphicsRangeReader range(frameHandle);
    if (!range) return {};
    const RangeFrame& frame = *frameHandle;

    const std::size_t pixelCount = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);
    const RangeFrameChannel selected = shownChannel(channel, displayOpts.scalarSource);
    const bool rgbAvailable = hasRgb(frame, pixelCount);
    const ResolvedColorSource resolved = resolveColorSource(displayOpts,
                                                            rgbAvailable,
                                                            bool(range.field(selected)),
                                                            true);
    // The quantity that is shown, which is Height for a frame without the selected one.
    const RangeFrameChannel mapped = resolved == ResolvedColorSource::Height ? RangeFrameChannel::Range : selected;
    const RainbowRangeKey rangeKey = rainbowRangeKeyFor(mapped);
    const QRect sourceRect = requestedRect.isNull()
        ? QRect(0, 0, frame.width, frame.height)
        : requestedRect.intersected(QRect(0, 0, frame.width, frame.height));
    if (!sourceRect.isValid()) return {};
    const QSize outputSize = requestedSize.isValid() ? requestedSize.boundedTo(sourceRect.size()) : sourceRect.size();
    const auto sourceX = [&](const int x) {
        return sourceRect.x() + static_cast<int>(static_cast<qint64>(x)
            * sourceRect.width() / outputSize.width());
    };
    const auto sourceY = [&](const int y) {
        return sourceRect.y() + static_cast<int>(static_cast<qint64>(y)
            * sourceRect.height() / outputSize.height());
    };
    QImage& buffer = m_buffers.acquire(outputSize, QImage::Format_RGB888);
    if (buffer.isNull()) return {};
    m_resolvedOptions = displayOpts;
    // Resolve the writable pointer once; scanLine() on a QImage is non-const
    // and must not run concurrently inside the OpenMP rows.
    uchar* const pixels = buffer.bits();
    const qsizetype stride = buffer.bytesPerLine();
    const RgbBytes invalidColor = colorToBytes(kInvalidDataColor);

    if (resolved == ResolvedColorSource::Unavailable
        || (resolved != ResolvedColorSource::Rgb && !range.field(mapped)))
    {
#pragma omp parallel for if(shouldParallelizeRows(outputSize.width(), outputSize.height()))
        for (int y = 0; y < outputSize.height(); ++y)
        {
            uchar* const line = pixels + static_cast<qsizetype>(y) * stride;
            for (int x = 0; x < outputSize.width(); ++x)
            {
                line[static_cast<qsizetype>(x) * 3] = invalidColor[0];
                line[static_cast<qsizetype>(x) * 3 + 1] = invalidColor[1];
                line[static_cast<qsizetype>(x) * 3 + 2] = invalidColor[2];
            }
        }
        return buffer;
    }

    if (resolved == ResolvedColorSource::Rgb && rgbAvailable)
    {
#pragma omp parallel for if(shouldParallelizeRows(outputSize.width(), outputSize.height()))
        for (int y = 0; y < outputSize.height(); ++y)
        {
            uchar* const line = pixels + static_cast<qsizetype>(y) * stride;
            const std::size_t rowOffset = static_cast<std::size_t>(sourceY(y))
                * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < outputSize.width(); ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(sourceX(x));
                const std::size_t sourceOffset = index * 3U;
                line[static_cast<qsizetype>(x) * 3] = frame.rgb[sourceOffset];
                line[static_cast<qsizetype>(x) * 3 + 1] = frame.rgb[sourceOffset + 1U];
                line[static_cast<qsizetype>(x) * 3 + 2] = frame.rgb[sourceOffset + 2U];
            }
        }
        return buffer;
    }

    double displayMin = 0.0;
    double displayMax = 1.0;
    const auto pinned = displayOpts.scalarRangeMode == ScalarRangeMode::FirstFrame
        ? m_pinnedRanges.find(rangeKey) : m_pinnedRanges.end();
    if (displayOpts.scalarRangeMode == ScalarRangeMode::Fixed)
    {
        const auto& fixed = displayOpts.rainbowRanges.at(rangeKey);
        displayMin = fixed.minimum;
        displayMax = fixed.maximum;
    }
    else if (pinned != m_pinnedRanges.end())
    {
        displayMin = pinned->second.minimum;
        displayMax = pinned->second.maximum;
    }
    else if (sourceRevision != 0U && sourceRevision == m_cachedRevision
             && channel == m_cachedChannel && displayOpts == m_cachedOptions)
    {
        displayMin = m_cachedMin;
        displayMax = m_cachedMax;
    }
    else
    {
        bool observed = false;
        range.visit(mapped, GraphicsLengthUnit::Millimeter, [&](const auto& values) {
            observed = hasFiniteRange(values, frame.width, frame.height,
                                      m_rowMin, m_rowMax, m_rowFound, displayMin, displayMax, cancelled);
        });
        if (cancelled && cancelled->load(std::memory_order_relaxed)) return {};
        if (!observed)
        {
            displayMin = 0.0;
            displayMax = 1.0;
        }
        // Match the 3D scalar policy: pin an observed range, never the empty-frame fallback.
        else if (displayOpts.scalarRangeMode == ScalarRangeMode::FirstFrame)
        {
            m_pinnedRanges[rangeKey] = {displayMin, displayMax};
        }
    }
    m_cachedRevision = sourceRevision;
    m_cachedChannel = channel;
    m_cachedOptions = displayOpts;
    m_cachedMin = displayMin;
    m_cachedMax = displayMax;
    // An empty FirstFrame has no observed range to export or pin yet.
    m_resolvedOptions.scalarRangeMode = displayOpts.scalarRangeMode == ScalarRangeMode::FirstFrame
        && m_pinnedRanges.count(rangeKey) == 0U ? ScalarRangeMode::FirstFrame : ScalarRangeMode::Fixed;
    m_resolvedOptions.rainbowRanges.at(rangeKey) = {displayMin, displayMax};
    displayMax = safeRangeMax(displayMin, displayMax);
    const double rangeSpan = displayMax - displayMin;

    // normalized * (size - 1) maps [0, 1] onto the table; +0.5 picks the nearest entry.
    const std::vector<RgbBytes>& lut = rainbowLut();
    const double lutScale = static_cast<double>(kRainbowLutSize - 1) / rangeSpan;
    const double lutMax = static_cast<double>(kRainbowLutSize - 1);
    range.visit(mapped, GraphicsLengthUnit::Millimeter, [&](const auto& values) {
        // Use a local variable: MSVC does not infer captures from OpenMP clauses.
        [[maybe_unused]] const bool parallel = shouldParallelizeRows(outputSize.width(), outputSize.height());
#pragma omp parallel for if(parallel)
        for (int y = 0; y < outputSize.height(); ++y)
        {
            uchar* const line = pixels + static_cast<qsizetype>(y) * stride;
            const int row = sourceY(y);
            for (int x = 0; x < outputSize.width(); ++x)
            {
                const double value = values(sourceX(x), row);
                RgbBytes color = invalidColor;
                if (value == value)
                {
                    // `!(p > 0)` also maps a NaN from 0 * inf (degenerate span) to the first entry.
                    const double scaled = (value - displayMin) * lutScale;
                    const double position = !(scaled > 0.0) ? 0.0 : std::min(scaled, lutMax);
                    color = lut[static_cast<std::size_t>(position + 0.5)];
                }
                line[static_cast<qsizetype>(x) * 3] = color[0];
                line[static_cast<qsizetype>(x) * 3 + 1] = color[1];
                line[static_cast<qsizetype>(x) * 3 + 2] = color[2];
            }
        }
    });
    return buffer;
}

void RangeFrameImageConverter::resetPinnedRange()
{
    m_pinnedRanges.clear();
    m_cachedRevision = 0;
}
