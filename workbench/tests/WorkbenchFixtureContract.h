#pragma once

#include "../WorkbenchFixtures.h"
#include "../../tests/GraphicsImageFixture.h"

#include <optional>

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

[[nodiscard]] inline std::optional<GraphicsImageReader> checkedFixtureImage(const GraphicsFrame& frame, ExpectedImage expected)
{
    const auto& metadata = frame.metadata();
    const bool joined = expected.width == 322;
    if (frame.images().size() != 1 || !frame.ranges().empty()
        || metadata.sourceName != "Synthetic workbench" || metadata.cohortId != "workbench"
        || metadata.frameIndex != expected.sequence
        || metadata.frameId != (joined ? kCompositeFrameId : kImageResourceId))
        return std::nullopt;
    const auto& resource = frame.images().front();
    const GraphicsImageHandle handle(frame, resource);
    const auto& image = *handle;
    const GraphicsImageReader reader(handle);
    if (resource.descriptor.id != kImageResourceId || !image.isValid() || !reader.isValid()
        || imageFormat(handle) != GraphicsPixelFormat::Mono8 || reader.info.componentBits != 8
        || image.width != expected.width || image.height != 97 || reader.stride != (joined ? 322 : 168)
        || reader.data() == nullptr || reader.data()[0] != expected.minimum)
        return std::nullopt;
    if (joined && (reader.data()[160] != 104 || reader.data()[161] != 28))
        return std::nullopt;
    std::uint64_t sum = 0;
    for (int y = 0; y < image.height; ++y) {
        const auto* row = reader.data() + static_cast<std::size_t>(y) * reader.stride;
        for (int x = 0; x < image.width; ++x)
            sum += row[x];
        if (!joined && row[image.width] != 0xcd)
            return std::nullopt;
    }
    return sum == expected.sum ? std::optional<GraphicsImageReader>(reader) : std::nullopt;
}

} // namespace ge::workbench::tests
