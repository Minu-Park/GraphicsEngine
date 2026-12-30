#pragma once

#include "data/GraphicsImageReader.h"

#include "GraphicsCpuProcessing.h"

#include <optional>

namespace GraphicsCpu {

struct ImageLineProfile
{
    PixelLine line;
    std::vector<double> distance;
    std::vector<double> values;
    SampleStatistics statistics;
};

// Exact raw values from one unpacked scalar plane (Mono8, little-endian
// Mono16, Mono32, Mono32Signed, Mono32Float), without decoding or copying
// the source. A null line selects the middle row. If clamping collapses the
// ends, sample the middle row but preserve the clamped line in the result.
// Distances accumulate between rounded samples in source pixels. All
// values remain in order, including NaN and infinities; only finite values
// contribute to population statistics. Other formats/layouts return null.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT std::optional<ImageLineProfile> profileImageLine(
    const GraphicsImageReader& image, PixelLine requested);

} // namespace GraphicsCpu
