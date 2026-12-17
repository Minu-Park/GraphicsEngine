#pragma once

#include "../WorkbenchFixtures.h"

namespace ge::workbench::tests {

// Both consumers inspect the same logical fixture, not a rendered screenshot.
// The sums intentionally exclude padding and therefore detect row repacking
// and crop/stride mistakes independently of the renderer's choice of output.
struct ExpectedImage
{
    int width;
    std::uint64_t sequence;
    std::uint64_t sum;
    int minimum;
};
inline constexpr ExpectedImage initial{161, 0, 1400292, 24};
inline constexpr ExpectedImage composite{322, 1, 1400292 + 1458140, 24};
inline constexpr ExpectedImage nextFrame{161, 2, 1515988, 32};

[[nodiscard]] inline const GraphicsImage* checkedFixtureImage(const GraphicsFrame& frame, ExpectedImage expected)
{
    const auto& metadata = frame.metadata();
    const bool joined = expected.width == 322;
    if (frame.images().size() != 1 || !frame.ranges().empty()
        || metadata.sourceName != "Synthetic workbench" || metadata.cohortId != "workbench"
        || metadata.loadedFromFile || metadata.frameIndex != expected.sequence
        || metadata.frameId != (joined ? kCompositeFrameId : kImageResourceId))
        return nullptr;
    const auto& resource = frame.images().front();
    const auto& image = resource.payload;
    if (resource.descriptor.id != kImageResourceId || !image.isValid()
        || image.pixelFormat != GraphicsImagePixelFormat::Mono8 || image.bitsPerPixel != 8
        || image.width != expected.width || image.height != 97 || image.stride != (joined ? 322 : 168)
        || image.frameSequence != expected.sequence || image.data()[0] != expected.minimum)
        return nullptr;
    if (joined && (image.data()[160] != 104 || image.data()[161] != 28))
        return nullptr;
    std::uint64_t sum = 0;
    for (int y = 0; y < image.height; ++y) {
        const auto* row = image.data() + static_cast<std::size_t>(y) * image.stride;
        for (int x = 0; x < image.width; ++x)
            sum += row[x];
        if (!joined && row[image.width] != 0xcd)
            return nullptr;
    }
    return sum == expected.sum ? &image : nullptr;
}

} // namespace ge::workbench::tests
